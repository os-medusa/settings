// Use of this source code is governed by the BSD-style license in LICENSE.
// A deliberately small, real Wayland server over socketpair: the helper is a
// separate process, receives independent protocol objects and real SHM fds.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wayland-server.h>
#include "wp-color-server.h"
#include "xdg-shell-server.h"
using namespace std::chrono_literals;
using Clock=std::chrono::steady_clock;

namespace {
enum class Scenario { Success, Missing, Duplicate, NoXr30, WrongMode,
                      NonFullscreen, Migrated, OutputChanged, Withdrawn,
                      Premature, Malformed, ParentGone, GoTimeout };
struct Server;
struct Surface {
    Server *s;
    wl_resource *object=nullptr,*role=nullptr,*top=nullptr,*pendingBuffer=nullptr;
    bool fullscreen=false,pq=false,srgb=false,mapped=false,child=false;
};
struct Output {
    Server *s; const char *name; wl_resource *resource=nullptr; wl_global *global=nullptr;
};
struct Server {
    Scenario scenario;
    wl_display *display=nullptr;
    wl_resource *cmOutput=nullptr,*selected=nullptr;
    Output left{this,"DP-1"}, right{this,"HDMI-A-1"};
    std::vector<std::unique_ptr<Surface>> surfaces;
    Surface *main=nullptr;
    bool configured=false,black=false,bright=false,sdr=false,explicitOutput=false,wrongTag=false;
    explicit Server(Scenario s):scenario(s){}
    ~Server(){if(display){wl_display_destroy_clients(display);wl_display_destroy(display);}}
};
template<class T>T &data(wl_resource *r){return *static_cast<T*>(wl_resource_get_user_data(r));}
void destroy(wl_client*,wl_resource *r){wl_resource_destroy(r);}
template<class Impl,class T>
wl_resource *resource(wl_client *client,const wl_interface *interface,uint32_t id,int version,
                      const Impl *implementation,T *user) {
    auto *r=wl_resource_create(client,interface,version,id);
    wl_resource_set_implementation(r,implementation,user,nullptr); return r;
}

const struct wl_surface_interface surfaceImpl {
    .destroy=destroy,
    .attach=[](wl_client*,wl_resource *r,wl_resource *b,int32_t,int32_t){ data<Surface>(r).pendingBuffer=b; },
    .damage=[](wl_client*,wl_resource*,int32_t,int32_t,int32_t,int32_t){},
    .commit=[](wl_client*,wl_resource *r) {
        auto &surf=data<Surface>(r); auto &s=*surf.s;
        if (surf.top && !s.configured) {
            wl_array states; wl_array_init(&states);
            if (s.scenario!=Scenario::NonFullscreen)
                *static_cast<uint32_t*>(wl_array_add(&states,sizeof(uint32_t)))=XDG_TOPLEVEL_STATE_FULLSCREEN;
            xdg_toplevel_send_configure(surf.top,640,480,&states); wl_array_release(&states);
            xdg_surface_send_configure(surf.role,wl_display_next_serial(s.display)); s.configured=true;
        }
        if (!surf.pendingBuffer) return;
        auto *b=wl_shm_buffer_get(surf.pendingBuffer);
        if (!b) {s.wrongTag=true;return;}
        wl_shm_buffer_begin_access(b);
        const auto *pixels=static_cast<const uint32_t*>(wl_shm_buffer_get_data(b));
        const auto n=size_t(wl_shm_buffer_get_stride(b))*wl_shm_buffer_get_height(b)/4;
        const bool allBlack=std::all_of(pixels,pixels+n,[](auto p){return p==0xc0000000u;});
        if (surf.child) {
            s.sdr=surf.srgb&&wl_shm_buffer_get_format(b)==WL_SHM_FORMAT_XRGB8888;
            s.wrongTag|=!s.sdr;
        } else {
            s.wrongTag|=!surf.pq||wl_shm_buffer_get_format(b)!=WL_SHM_FORMAT_XRGB2101010;
            if (!surf.mapped) {
                s.black=allBlack; surf.mapped=true;
                wl_surface_send_enter(r,s.left.resource);
            } else if (!allBlack) {
                s.bright=true;
            }
        }
        wl_shm_buffer_end_access(b); wl_buffer_send_release(surf.pendingBuffer); surf.pendingBuffer=nullptr;
    },
};
const struct wl_compositor_interface compositorImpl{
    .create_surface=[](wl_client *c,wl_resource *r,uint32_t id) {
        auto &s=data<Server>(r);
        auto surface=std::make_unique<Surface>();surface->s=&s;
        surface->object=resource(c,&wl_surface_interface,id,1,&surfaceImpl,surface.get());
        s.surfaces.push_back(std::move(surface));
    },
};
const struct wl_subsurface_interface subImpl {
    .destroy=destroy,
    .set_position=[](wl_client*,wl_resource*,int32_t,int32_t){}
};
const struct wl_subcompositor_interface subcompositorImpl {
    .destroy=destroy,
    .get_subsurface=[](wl_client *c,wl_resource*,uint32_t id,wl_resource *child,wl_resource*) {
        auto &s=data<Surface>(child); s.child=true;
        resource(c,&wl_subsurface_interface,id,1,&subImpl,&s);
    }
};
const struct xdg_toplevel_interface topImpl {
    .destroy=destroy,
    .set_title=[](wl_client*,wl_resource*,const char*){},
    .set_app_id=[](wl_client*,wl_resource*,const char*){},
    .set_fullscreen=[](wl_client*,wl_resource *r,wl_resource *out){
        auto &s=data<Surface>(r);s.fullscreen=true;
        s.s->explicitOutput=out==s.s->left.resource;
    }
};
const struct xdg_surface_interface roleImpl {
    .destroy=destroy,
    .get_toplevel=[](wl_client *c,wl_resource *r,uint32_t id) {
        auto &s=data<Surface>(r); s.top=resource(c,&xdg_toplevel_interface,id,1,&topImpl,&s);s.s->main=&s;
    },
    .set_window_geometry=[](wl_client*,wl_resource*,int32_t,int32_t,int32_t,int32_t){},
    .ack_configure=[](wl_client*,wl_resource*,uint32_t){}
};
const struct xdg_wm_base_interface shellImpl {
    .destroy=destroy,
    .get_xdg_surface=[](wl_client *c,wl_resource*,uint32_t id,wl_resource *surf) {
        auto &s=data<Surface>(surf); s.role=resource(c,&xdg_surface_interface,id,1,&roleImpl,&s);
    },
    .pong=[](wl_client*,wl_resource*,uint32_t){}
};
const struct wp_image_description_v1_interface imageImpl {
    .destroy=destroy,
    .get_information=[](wl_client *c,wl_resource *r,uint32_t id) {
        const bool pq=wl_resource_get_user_data(r)!=nullptr;
        auto *i=wl_resource_create(c,&wp_image_description_info_v1_interface,1,id);
        wp_image_description_info_v1_send_primaries_named(i,pq?WP_COLOR_MANAGER_V1_PRIMARIES_BT2020:WP_COLOR_MANAGER_V1_PRIMARIES_SRGB);
        wp_image_description_info_v1_send_tf_named(i,pq?WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ:WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_SRGB);
        wp_image_description_info_v1_send_done(i); wl_resource_destroy(i);
    }
};
void image(wl_client *c,uint32_t id,bool pq) {
    static int marker;
    auto *r=resource(c,&wp_image_description_v1_interface,id,1,&imageImpl,pq?&marker:nullptr);
    wp_image_description_v1_send_ready(r,pq?1:2);
}
const struct wp_color_management_output_v1_interface outputImpl {
    .destroy=destroy,
    .get_image_description=[](wl_client *c,wl_resource *r,uint32_t id){
        image(c,id,data<Server>(r).scenario!=Scenario::WrongMode);
    }
};
const struct wp_color_management_surface_v1_interface colorSurfImpl{
    .destroy=destroy,
    .set_image_description=[](wl_client*,wl_resource *r,wl_resource *i,uint32_t intent){
        auto &s=data<Surface>(r);
        s.s->wrongTag|=intent!=WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL;
        s.pq=wl_resource_get_user_data(i)!=nullptr;s.srgb=!s.pq;
    }
};
struct Params{uint32_t tf=0,prim=0;};
const struct wp_image_description_creator_params_v1_interface paramsImpl {
    .create=[](wl_client *c,wl_resource *r,uint32_t id){
        auto &p=data<Params>(r);
        const bool pq=p.tf==WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ&&p.prim==WP_COLOR_MANAGER_V1_PRIMARIES_BT2020;
        image(c,id,pq); wl_resource_destroy(r);
    },
    .set_tf_named=[](wl_client*,wl_resource *r,uint32_t v){data<Params>(r).tf=v;},
    .set_primaries_named=[](wl_client*,wl_resource *r,uint32_t v){data<Params>(r).prim=v;},
};
const struct wp_color_manager_v1_interface colorImpl {
    .destroy=destroy,
    .get_output=[](wl_client *c,wl_resource *r,uint32_t id,wl_resource *out) {
        auto &s=data<Server>(r); s.selected=out;
        s.cmOutput=resource(c,&wp_color_management_output_v1_interface,id,1,&outputImpl,&s);
    },
    .get_surface=[](wl_client *c,wl_resource*,uint32_t id,wl_resource *surf) {
        resource(c,&wp_color_management_surface_v1_interface,id,1,&colorSurfImpl,&data<Surface>(surf));
    },
    .create_parametric_creator=[](wl_client *c,wl_resource*,uint32_t id) {
        auto *r=wl_resource_create(c,&wp_image_description_creator_params_v1_interface,1,id);
        wl_resource_set_implementation(r,&paramsImpl,new Params,
            [](wl_resource *r){delete &data<Params>(r);});
    }
};
void bindColor(wl_client *c,void *d,uint32_t,uint32_t id) {
    auto *r=resource(c,&wp_color_manager_v1_interface,id,1,&colorImpl,static_cast<Server*>(d));
    wp_color_manager_v1_send_supported_intent(r,WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL);
    wp_color_manager_v1_send_supported_feature(r,WP_COLOR_MANAGER_V1_FEATURE_PARAMETRIC);
    wp_color_manager_v1_send_supported_primaries_named(r,WP_COLOR_MANAGER_V1_PRIMARIES_BT2020);
    wp_color_manager_v1_send_supported_primaries_named(r,WP_COLOR_MANAGER_V1_PRIMARIES_SRGB);
    wp_color_manager_v1_send_supported_tf_named(r,WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ);
    wp_color_manager_v1_send_supported_tf_named(r,WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_SRGB);
    wp_color_manager_v1_send_done(r);
}
void bindOutput(wl_client *c,void *d,uint32_t version,uint32_t id) {
    auto &o=*static_cast<Output*>(d);
    o.resource=wl_resource_create(c,&wl_output_interface,version,id);
    wl_output_send_name(o.resource,o.name); wl_output_send_done(o.resource);
}
bool setup(Server &s) {
    s.display=wl_display_create(); if(!s.display)return false;
    s.left.name=s.scenario==Scenario::Missing?"DP-2":"DP-1";
    if(s.scenario==Scenario::Duplicate)s.right.name="DP-1";
    s.left.global=wl_global_create(s.display,&wl_output_interface,4,&s.left,bindOutput);
    s.right.global=wl_global_create(s.display,&wl_output_interface,4,&s.right,bindOutput);
    if(!s.left.global||!s.right.global||wl_display_init_shm(s.display)<0)return false;
    if(s.scenario!=Scenario::NoXr30)wl_display_add_shm_format(s.display,WL_SHM_FORMAT_XRGB2101010);
    return wl_global_create(s.display,&wl_compositor_interface,1,&s,[](wl_client *c,void*d,uint32_t,uint32_t id){
        resource(c,&wl_compositor_interface,id,1,&compositorImpl,static_cast<Server*>(d));
    }) && wl_global_create(s.display,&wl_subcompositor_interface,1,&s,[](wl_client *c,void*d,uint32_t,uint32_t id){
        resource(c,&wl_subcompositor_interface,id,1,&subcompositorImpl,static_cast<Server*>(d));
    }) && wl_global_create(s.display,&xdg_wm_base_interface,1,&s,[](wl_client *c,void*d,uint32_t,uint32_t id){
        resource(c,&xdg_wm_base_interface,id,1,&shellImpl,static_cast<Server*>(d));
    }) && wl_global_create(s.display,&wp_color_manager_v1_interface,1,&s,bindColor);
}

bool run(const char *helper,Scenario scenario) {
    Server s(scenario); if(!setup(s))return false;
    int sock[2],input[2],output[2];
    if(socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,sock)<0
        ||pipe2(input,O_CLOEXEC)<0||pipe2(output,O_CLOEXEC)<0)return false;
    pid_t pid=fork();
    if(pid==0){
        close(sock[0]);close(input[1]);close(output[0]);
        dup2(input[0],STDIN_FILENO);dup2(output[1],STDOUT_FILENO);
        close(input[0]);close(output[1]);
        fcntl(sock[1],F_SETFD,0);
        const auto fd=std::to_string(sock[1]);setenv("WAYLAND_SOCKET",fd.c_str(),1);
        execl(helper,helper,"--output","DP-1","--peak","1000","--sdr-white","203",nullptr);_exit(127);
    }
    close(sock[1]);close(input[0]);close(output[1]);
    if(pid<0)return false;
    wl_client_create(s.display,sock[0]);fcntl(output[0],F_SETFL,O_NONBLOCK);
    auto writeInput=[&](const char *command){return write(input[1],command,strlen(command))==ssize_t(strlen(command));};
    if(scenario==Scenario::Premature)writeInput("GO 1\n");
    std::string messages; bool ready=false,shown=false,valid=true,exited=false;int status=0;
    auto deadline=Clock::now()+((scenario==Scenario::GoTimeout)?8s:3s);
    while(Clock::now()<deadline){
        wl_event_loop_dispatch(wl_display_get_event_loop(s.display),10);wl_display_flush_clients(s.display);
        char buf[64];ssize_t n;
        while((n=read(output[0],buf,sizeof buf))>0)messages.append(buf,n);
        if(!ready&&messages.find("READY 1\n")!=std::string::npos){
            ready=true;valid&=s.black&&!s.bright&&s.explicitOutput&&s.selected==s.left.resource;
            switch(scenario){
            case Scenario::Success:valid&=writeInput("GO 1\n");break;
            case Scenario::Migrated:wl_surface_send_enter(s.main->object,s.right.resource);break;
            case Scenario::OutputChanged:wp_color_management_output_v1_send_image_description_changed(s.cmOutput);break;
            case Scenario::Withdrawn:wl_global_remove(s.left.global);break;
            case Scenario::Malformed:valid&=writeInput("GO 2\n");break;
            case Scenario::ParentGone:close(input[1]);input[1]=-1;break;
            default:break;
            }
        }
        if(!shown&&messages.find("SHOWN 1\n")!=std::string::npos){
            shown=true;valid&=scenario==Scenario::Success&&s.bright&&s.sdr&&!s.wrongTag;
            writeInput("STOP 1\n");
        }
        if(waitpid(pid,&status,WNOHANG)==pid){exited=true;break;}
    }
    if(!exited){kill(pid,SIGKILL);waitpid(pid,&status,0);}
    if(input[1]>=0)close(input[1]);close(output[0]);
    valid&=exited&&WIFEXITED(status)&&!s.wrongTag;
    if(scenario==Scenario::Success)valid&=ready&&shown&&s.bright&&WEXITSTATUS(status)==0;
    else {
        valid&=!shown&&!s.bright;
        const bool afterReady=scenario==Scenario::Migrated||scenario==Scenario::OutputChanged||scenario==Scenario::Withdrawn||
            scenario==Scenario::Malformed||scenario==Scenario::ParentGone||scenario==Scenario::GoTimeout;
        valid&=ready==afterReady;
        if(scenario!=Scenario::ParentGone)valid&=WEXITSTATUS(status)!=0;
    }
    return valid;
}
}
int main(int argc,char **argv){
    if(argc!=2)return 2;signal(SIGPIPE,SIG_IGN);
    for(Scenario s:{Scenario::Success,Scenario::Missing,Scenario::Duplicate,Scenario::NoXr30,Scenario::WrongMode,
                   Scenario::NonFullscreen,Scenario::Migrated,Scenario::OutputChanged,Scenario::Withdrawn,
                   Scenario::Premature,Scenario::Malformed,Scenario::ParentGone,Scenario::GoTimeout}){
        const bool ok=run(argv[1],s);std::printf("wire scenario %d: %s\n",int(s),ok?"PASS":"FAIL");
        if(!ok)return 1;
    }
}
