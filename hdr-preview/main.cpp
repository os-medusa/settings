// Copyright 2026 The Cutefish developers.
// BSD-style license; see LICENSE. Protocol initialization follows the native
// diagnostic in cutefish-compositor/tests/hdr-probe/probe.cpp.
#include "pattern.h"
#include "wp-color.h"
#include "xdg-shell.h"

#include <bit>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

namespace {
using namespace cutefish::hdrpreview;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

struct Preview {
    explicit Preview(Options options) : options(std::move(options)) {}
    Options options;
    Clock::time_point overall = Clock::now() + 60s;
    Clock::time_point deadline = Clock::now() + 10s;
    Control control;
    bool running = true, failed = false, waiting = false, authorized = false, shown = false;
    bool enumerated = false, configured = false, black = false, entered = false, childEntered = false;
    bool managerDone = false, pq = false, srgb = false, bt2020 = false, srgbPrimary = false;
    bool parametric = false, perceptual = false, xr30 = false;
    bool fullscreen = false, outputInfoDone = false, outputPq = false, outputBt2020 = false;
    int width = 0, height = 0, pendingWidth = 0, pendingHeight = 0;
    wl_display *display = nullptr;
    wl_registry *registry = nullptr;
    wl_compositor *compositor = nullptr;
    wl_subcompositor *subcompositor = nullptr;
    wl_shm *shm = nullptr;
    xdg_wm_base *shell = nullptr;
    wp_color_manager_v1 *manager = nullptr;
    wp_color_management_output_v1 *colorOutput = nullptr;
    wl_surface *surface = nullptr, *sdrSurface = nullptr;
    xdg_surface *role = nullptr;
    wp_color_management_surface_v1 *hdrColor = nullptr, *sdrColor = nullptr;
    wl_buffer *blackBuffer = nullptr, *hdrBuffer = nullptr, *sdrBuffer = nullptr;
    struct Description {
        Preview *owner;
        wp_image_description_v1 *object = nullptr;
        bool ready = false;
    } hdr{this}, sdr{this}, outputDesc{this};
    struct Output {
        Preview *owner;
        uint32_t id;
        wl_output *object;
        std::string name;
        bool done = false;
    };
    std::vector<std::unique_ptr<Output>> outputs;
    Output *target = nullptr;
    struct Seat {
        Preview *owner;
        uint32_t id;
        wl_seat *object;
        wl_keyboard *keyboard = nullptr;
        wl_pointer *pointer = nullptr;
    };
    std::vector<std::unique_ptr<Seat>> seats;
    std::vector<uint32_t> coreGlobals;

    ~Preview() { if (display) wl_display_disconnect(display); } // no blocking teardown

    void stop(const char *message = nullptr) {
        if (running && message) {
            std::fprintf(stderr, "HDR preview: %s\n", message);
            failed = true;
        }
        running = false;
    }
    bool emit(std::string_view line) {
        // These are short atomic pipe writes. Never block on a hung parent.
        if (::write(STDOUT_FILENO,line.data(),line.size()) != ssize_t(line.size())) {
            stop("parent status pipe closed or blocked"); return false;
        }
        return true;
    }
    void readControl() {
        // Read all available input before showing content; STOP or EOF wins
        // over any GO that may have arrived in the same event-loop iteration.
        bool go = false;
        for (;;) {
            char bytes[64];
            const auto n = ::read(STDIN_FILENO,bytes,sizeof bytes);
            if (n == 0) { stop(); return; }
            if (n < 0) {
                if (errno == EINTR) continue;
                if (errno != EAGAIN && errno != EWOULDBLOCK) stop("control pipe failed");
                break;
            }
            switch (control.feed({bytes,size_t(n)},waiting && !authorized)) {
            case Command::Go: go = true; break;
            case Command::Stop: stop(); return;
            case Command::Invalid: stop("invalid or premature control message"); return;
            case Command::Continue: break;
            }
        }
        if (go && running && control.line.empty()) authorized = true;
    }
    bool pump() {
        if (!running) return false;
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::min(deadline,overall)-Clock::now()).count();
        if (remaining <= 0) { stop(shown ? nullptr : "handshake deadline expired"); return false; }
        // Canonical prepare/read protocol including socket back-pressure.
        while (wl_display_prepare_read(display) != 0) {
            if (wl_display_dispatch_pending(display) < 0) { stop("Wayland error"); return false; }
            if (!running) return false;
        }
        const int flushed = wl_display_flush(display);
        if (flushed < 0 && errno != EAGAIN) {
            wl_display_cancel_read(display); stop("Wayland flush failed"); return false;
        }
        pollfd fds[]{{wl_display_get_fd(display),short(POLLIN|(flushed < 0 ? POLLOUT : 0)),0},
                     {STDIN_FILENO,POLLIN,0}};
        const int count = poll(fds,2,int(remaining));
        if (count <= 0) {
            wl_display_cancel_read(display);
            if (count < 0 && errno == EINTR) return running;
            stop(count == 0 && shown ? nullptr : "control / Wayland timeout");
            return false;
        }
        if (fds[0].revents & POLLIN) {
            if (wl_display_read_events(display) < 0) { stop("Wayland read failed"); return false; }
        } else wl_display_cancel_read(display);
        if (fds[0].revents & (POLLERR|POLLHUP|POLLNVAL)) { stop("Wayland disconnected"); return false; }
        if (wl_display_dispatch_pending(display) < 0) { stop("Wayland dispatch failed"); return false; }
        if (running && fds[1].revents) readControl();
        return running;
    }
    bool sync() {
        bool done = false;
        auto *callback = wl_display_sync(display);
        static const wl_callback_listener listener {
            [](void *data, wl_callback *cb, uint32_t) {
                *static_cast<bool*>(data) = true; wl_callback_destroy(cb);
            }
        };
        wl_callback_add_listener(callback,&listener,&done);
        while (!done && pump()) {}
        if (!done) wl_callback_destroy(callback);
        return running && done;
    }

    static void outputGlobal(Preview &p, uint32_t id, uint32_t version) {
        if (p.enumerated) { p.stop("output topology changed"); return; }
        // All outputs need v4 names to establish uniqueness; there is no
        // fallback by connector index, label, geometry, or first output.
        if (version < 4) { p.stop("unnamed wl_output"); return; }
        auto out = std::make_unique<Output>(Output{&p,id,static_cast<wl_output*>(
                    wl_registry_bind(p.registry,id,&wl_output_interface,4)),{},false});
        static const wl_output_listener listener {
            .geometry = [](void *d,wl_output*,int32_t,int32_t,int32_t,int32_t,int32_t,
                           const char*,const char*,int32_t) { changedOutput(d); },
            .mode = [](void *d,wl_output*,uint32_t,int32_t,int32_t,int32_t) { changedOutput(d); },
            .done = [](void *d,wl_output*) { static_cast<Output*>(d)->done = true; },
            .scale = [](void *d,wl_output*,int32_t) { changedOutput(d); },
            .name = [](void *d,wl_output*,const char *name) {
                auto &o = *static_cast<Output*>(d);
                if (o.owner->enumerated && o.name != name) o.owner->stop("output identity changed");
                o.name = name;
            },
            .description = [](void *d,wl_output*,const char*) { changedOutput(d); }
        };
        wl_output_add_listener(out->object,&listener,out.get());
        p.outputs.push_back(std::move(out));
    }
    static void changedOutput(void *data) {
        auto &o = *static_cast<Output*>(data);
        if (o.owner->enumerated) o.owner->stop("output configuration changed");
    }
    static void seatGlobal(Preview &p, uint32_t id) {
        auto seat = std::make_unique<Seat>(Seat{&p,id,static_cast<wl_seat*>(
                    wl_registry_bind(p.registry,id,&wl_seat_interface,1))});
        static const wl_seat_listener listener {
            .capabilities = [](void *d,wl_seat *s,uint32_t caps) {
                auto &seat = *static_cast<Seat*>(d);
                if (caps & WL_SEAT_CAPABILITY_KEYBOARD) {
                    if (!seat.keyboard) {
                        seat.keyboard = wl_seat_get_keyboard(s);
                        static const wl_keyboard_listener k {
                            .keymap = [](void*,wl_keyboard*,uint32_t,int32_t fd,uint32_t){ close(fd); },
                            .enter = [](void*,wl_keyboard*,uint32_t,wl_surface*,wl_array*){},
                            .leave = [](void*,wl_keyboard*,uint32_t,wl_surface*){},
                            .key = [](void *d,wl_keyboard*,uint32_t,uint32_t,uint32_t key,uint32_t state) {
                                if (key == KEY_ESC && state == WL_KEYBOARD_KEY_STATE_PRESSED)
                                    static_cast<Seat*>(d)->owner->stop();
                            },
                            .modifiers = [](void*,wl_keyboard*,uint32_t,uint32_t,uint32_t,uint32_t,uint32_t){}
                        };
                        wl_keyboard_add_listener(seat.keyboard,&k,&seat);
                    }
                } else if (seat.keyboard) { wl_keyboard_destroy(seat.keyboard); seat.keyboard=nullptr; }
                if (caps & WL_SEAT_CAPABILITY_POINTER) {
                    if (!seat.pointer) {
                        seat.pointer = wl_seat_get_pointer(s);
                        static const wl_pointer_listener pt {
                            .enter = [](void*,wl_pointer*,uint32_t,wl_surface*,wl_fixed_t,wl_fixed_t){},
                            .leave = [](void*,wl_pointer*,uint32_t,wl_surface*){},
                            .motion = [](void*,wl_pointer*,uint32_t,wl_fixed_t,wl_fixed_t){},
                            .button = [](void *d,wl_pointer*,uint32_t,uint32_t,uint32_t,uint32_t state) {
                                if (state == WL_POINTER_BUTTON_STATE_PRESSED)
                                    static_cast<Seat*>(d)->owner->stop();
                            },
                            .axis = [](void*,wl_pointer*,uint32_t,uint32_t,wl_fixed_t){}
                        };
                        wl_pointer_add_listener(seat.pointer,&pt,&seat);
                    }
                } else if (seat.pointer) { wl_pointer_destroy(seat.pointer); seat.pointer=nullptr; }
            },
            .name = nullptr
        };
        wl_seat_add_listener(seat->object,&listener,seat.get());
        p.seats.push_back(std::move(seat));
    }
    static void discover(void *data,wl_registry *reg,uint32_t id,const char *iface,uint32_t version) {
        auto &p = *static_cast<Preview*>(data);
        if (!p.running) return;
        std::string_view n(iface);
        if (n == "wl_output") { outputGlobal(p,id,version); return; }
        if (n == "wl_seat") { seatGlobal(p,id); return; }
        if (n == "wl_compositor" && !p.compositor)
            p.compositor = static_cast<wl_compositor*>(wl_registry_bind(reg,id,&wl_compositor_interface,1));
        else if (n == "wl_subcompositor" && !p.subcompositor)
            p.subcompositor = static_cast<wl_subcompositor*>(wl_registry_bind(reg,id,&wl_subcompositor_interface,1));
        else if (n == "wl_shm" && !p.shm) {
            p.shm = static_cast<wl_shm*>(wl_registry_bind(reg,id,&wl_shm_interface,1));
            static const wl_shm_listener listener {
                [](void *d,wl_shm*,uint32_t fmt) {
                    if (fmt == WL_SHM_FORMAT_XRGB2101010) static_cast<Preview*>(d)->xr30 = true;
                }
            }; wl_shm_add_listener(p.shm,&listener,&p);
        } else if (n == "xdg_wm_base" && !p.shell) {
            p.shell = static_cast<xdg_wm_base*>(wl_registry_bind(reg,id,&xdg_wm_base_interface,1));
            static const xdg_wm_base_listener listener {
                [](void*,xdg_wm_base *s,uint32_t serial){ xdg_wm_base_pong(s,serial); }
            }; xdg_wm_base_add_listener(p.shell,&listener,&p);
        } else if (n == "wp_color_manager_v1" && !p.manager) {
            p.manager = static_cast<wp_color_manager_v1*>(wl_registry_bind(reg,id,&wp_color_manager_v1_interface,1));
            static const wp_color_manager_v1_listener listener {
                .supported_intent = [](void *d,wp_color_manager_v1*,uint32_t i) {
                    static_cast<Preview*>(d)->perceptual |= i == WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL;
                },
                .supported_feature = [](void *d,wp_color_manager_v1*,uint32_t f) {
                    static_cast<Preview*>(d)->parametric |= f == WP_COLOR_MANAGER_V1_FEATURE_PARAMETRIC;
                },
                .supported_tf_named = [](void *d,wp_color_manager_v1*,uint32_t f) {
                    auto &p=*static_cast<Preview*>(d);
                    p.pq |= f == WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ;
                    p.srgb |= f == WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_SRGB;
                },
                .supported_primaries_named = [](void *d,wp_color_manager_v1*,uint32_t f) {
                    auto &p=*static_cast<Preview*>(d);
                    p.bt2020 |= f == WP_COLOR_MANAGER_V1_PRIMARIES_BT2020;
                    p.srgbPrimary |= f == WP_COLOR_MANAGER_V1_PRIMARIES_SRGB;
                },
                .done = [](void *d,wp_color_manager_v1*) { static_cast<Preview*>(d)->managerDone = true; }
            }; wp_color_manager_v1_add_listener(p.manager,&listener,&p);
        } else return;
        p.coreGlobals.push_back(id);
    }
    static void remove(void *d,wl_registry*,uint32_t id) {
        auto &p=*static_cast<Preview*>(d);
        // Abort on removal of a bound global or any enumerated output. Seat
        // withdrawal also means we cannot rely on local dismissal.
        if (std::ranges::find(p.coreGlobals,id)!=p.coreGlobals.end()
            || std::ranges::any_of(p.outputs,[&](auto &o){return o->id==id;})
            || std::ranges::any_of(p.seats,[&](auto &s){return s->id==id;}))
            p.stop("required global removed");
    }

    static void observe(Description &desc) {
        static const wp_image_description_v1_listener listener {
            .failed = [](void *d,wp_image_description_v1*,uint32_t,const char*) {
                static_cast<Description*>(d)->owner->stop("image description rejected");
            },
            .ready = [](void *d,wp_image_description_v1*,uint32_t id) {
                auto &desc=*static_cast<Description*>(d);
                if (!id) desc.owner->stop("invalid image identity"); else desc.ready=true;
            }
        };
        wp_image_description_v1_add_listener(desc.object,&listener,&desc);
    }
    void createDescription(Description &desc,uint32_t prim,uint32_t tf) {
        auto *params=wp_color_manager_v1_create_parametric_creator(manager);
        wp_image_description_creator_params_v1_set_primaries_named(params,prim);
        wp_image_description_creator_params_v1_set_tf_named(params,tf);
        desc.object=wp_image_description_creator_params_v1_create(params);
        observe(desc);
    }
    bool connect() {
        display=wl_display_connect(nullptr);
        if (!display) { stop("cannot connect to Wayland"); return false; }
        registry=wl_display_get_registry(display);
        static const wl_registry_listener listener{discover,remove};
        wl_registry_add_listener(registry,&listener,this);
        if (!sync() || !sync()) return false;
        enumerated=true;
        for (auto &o : outputs) {
            if (!o->done || o->name.empty()) { stop("output identity unavailable"); return false; }
            if (o->name == options.output) {
                if (target) { stop("ambiguous output name"); return false; }
                target=o.get();
            }
        }
        if (!target || !compositor || !subcompositor || !shell || !shm || !managerDone
            || !parametric || !perceptual || !xr30 || !pq || !bt2020 || !srgb || !srgbPrimary) {
            stop("selected output or required 10-bit PQ / sRGB capability unavailable"); return false;
        }
        colorOutput=wp_color_manager_v1_get_output(manager,target->object);
        static const wp_color_management_output_v1_listener changed {
            [](void *d,wp_color_management_output_v1*) {
                static_cast<Preview*>(d)->stop("output image description changed");
            }
        };
        wp_color_management_output_v1_add_listener(colorOutput,&changed,this);
        outputDesc.object=wp_color_management_output_v1_get_image_description(colorOutput);
        observe(outputDesc);
        createDescription(hdr,WP_COLOR_MANAGER_V1_PRIMARIES_BT2020,WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ);
        createDescription(sdr,WP_COLOR_MANAGER_V1_PRIMARIES_SRGB,WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_SRGB);
        while (!(hdr.ready && sdr.ready && outputDesc.ready) && pump()) {}
        if (!running) return false;
        auto *info=wp_image_description_v1_get_information(outputDesc.object);
        static const wp_image_description_info_v1_listener inf {
            .done = [](void *d,wp_image_description_info_v1 *i) {
                static_cast<Preview*>(d)->outputInfoDone=true; wp_image_description_info_v1_destroy(i);
            },
            .icc_file = [](void*,wp_image_description_info_v1*,int32_t fd,uint32_t){ close(fd); },
            .primaries = [](void*,wp_image_description_info_v1*,int32_t,int32_t,int32_t,int32_t,int32_t,int32_t,int32_t,int32_t){},
            .primaries_named = [](void *d,wp_image_description_info_v1*,uint32_t p) {
                static_cast<Preview*>(d)->outputBt2020=p==WP_COLOR_MANAGER_V1_PRIMARIES_BT2020;
            },
            .tf_power = [](void*,wp_image_description_info_v1*,uint32_t){},
            .tf_named = [](void *d,wp_image_description_info_v1*,uint32_t tf) {
                static_cast<Preview*>(d)->outputPq=tf==WP_COLOR_MANAGER_V1_TRANSFER_FUNCTION_ST2084_PQ;
            },
            .luminances = [](void*,wp_image_description_info_v1*,uint32_t,uint32_t,uint32_t){},
            .target_primaries = [](void*,wp_image_description_info_v1*,int32_t,int32_t,int32_t,int32_t,int32_t,int32_t,int32_t,int32_t){},
            .target_luminance = [](void*,wp_image_description_info_v1*,uint32_t,uint32_t){},
            .target_max_cll = [](void*,wp_image_description_info_v1*,uint32_t){},
            .target_max_fall = [](void*,wp_image_description_info_v1*,uint32_t){}
        };
        wp_image_description_info_v1_add_listener(info,&inf,this);
        while (!outputInfoDone && pump()) {}
        if (!running) return false;
        if (!outputPq || !outputBt2020) { stop("selected output not described as BT.2020 PQ"); return false; }
        return true;
    }

    enum class Buffer { Black, Hdr, Sdr };
    wl_buffer *buffer(int w,int h,Buffer kind) {
        if (w <= 0 || h <= 0 || int64_t(w)*h > 16*1024*1024) return nullptr;
        const int size=w*h*4;
        const int fd=memfd_create("cutefish-hdr-preview", MFD_CLOEXEC);
        if (fd<0) return nullptr;
        if (ftruncate(fd,size)<0) { close(fd); return nullptr; }
        void *m=mmap(nullptr,size,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
        if (m==MAP_FAILED) { close(fd); return nullptr; }
        auto *pixels=static_cast<uint32_t*>(m);
        if (kind==Buffer::Black) std::fill_n(pixels,size/4,rgb(0,0,0,true));
        else {
            // Only the row category matters, not y within that band. Cache
            // rows instead of millions of redundant pow() calls.
            int prior=-1;
            for (int y=0;y<h;++y) {
                const double v=(y+.5)/h;
                const int category=kind==Buffer::Sdr?0 : v>=.16&&v<.20?4 : v>=.26&&v<.38?1
                    : v>=.44&&v<.50?2 : v>=.55&&v<.59?3 : 0;
                auto *row=pixels+y*w;
                if (category==prior) std::memcpy(row,row-w,w*4);
                else for (int x=0;x<w;++x)
                    row[x]=kind==Buffer::Sdr?sdrPixel(x,w):hdrPixel(x,y,w,h,options);
                prior=category;
            }
        }
        munmap(m,size);
        auto *pool=wl_shm_create_pool(shm,fd,size); close(fd);
        auto *b=wl_shm_pool_create_buffer(pool,0,w,h,w*4,
                        kind==Buffer::Sdr?WL_SHM_FORMAT_XRGB8888:WL_SHM_FORMAT_XRGB2101010);
        wl_shm_pool_destroy(pool); return b;
    }
    static void observeSurface(wl_surface *surface,Preview *p) {
        static const wl_surface_listener listener {
            .enter = [](void *d,wl_surface *s,wl_output *o) {
                auto &p=*static_cast<Preview*>(d);
                if (o != p.target->object) { p.stop("surface entered a different output"); return; }
                (s==p.surface?p.entered:p.childEntered)=true;
            },
            .leave = [](void *d,wl_surface*,wl_output*) {
                static_cast<Preview*>(d)->stop("surface left an output");
            }
        };
        wl_surface_add_listener(surface,&listener,p);
    }
    bool createBlack() {
        surface=wl_compositor_create_surface(compositor);
        observeSurface(surface,this);
        role=xdg_wm_base_get_xdg_surface(shell,surface);
        auto *top=xdg_surface_get_toplevel(role);
        static const xdg_toplevel_listener toplevel {
            .configure = [](void *d,xdg_toplevel*,int32_t w,int32_t h,wl_array *states) {
                auto &p=*static_cast<Preview*>(d);
                p.pendingWidth=w; p.pendingHeight=h; p.fullscreen=false;
                if (states && states->size % sizeof(uint32_t)==0) {
                    auto *words=static_cast<const uint32_t*>(states->data);
                    for (size_t i=0;i<states->size/sizeof(uint32_t);++i)
                        p.fullscreen |= words[i]==XDG_TOPLEVEL_STATE_FULLSCREEN;
                }
            },
            .close = [](void *d,xdg_toplevel*) { static_cast<Preview*>(d)->stop(); }
        };
        xdg_toplevel_add_listener(top,&toplevel,this);
        static const xdg_surface_listener config {
            [](void *d,xdg_surface *role,uint32_t serial) {
                auto &p=*static_cast<Preview*>(d);
                if (!p.running) return;
                if (!p.fullscreen || !validSize(p.pendingWidth,p.pendingHeight)
                    || (p.configured && (p.width!=p.pendingWidth || p.height!=p.pendingHeight))) {
                    p.stop("fullscreen configure rejected or changed"); return;
                }
                xdg_surface_ack_configure(role,serial);
                if (!p.configured) {
                    p.width=p.pendingWidth; p.height=p.pendingHeight; p.configured=true;
                    p.blackBuffer=p.buffer(p.width,p.height,Buffer::Black);
                    if (!p.blackBuffer) { p.stop("black sentinel allocation failed"); return; }
                    xdg_surface_set_window_geometry(role,0,0,p.width,p.height);
                    wp_color_management_surface_v1_set_image_description(p.hdrColor,p.hdr.object,
                            WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL);
                    wl_surface_attach(p.surface,p.blackBuffer,0,0);
                    wl_surface_damage(p.surface,0,0,p.width,p.height);
                    p.black=true;
                }
                wl_surface_commit(p.surface);
            }
        };
        xdg_surface_add_listener(role,&config,this);
        hdrColor=wp_color_manager_v1_get_surface(manager,surface);
        xdg_toplevel_set_app_id(top,"org.cutefish.Settings.HdrPreview");
        xdg_toplevel_set_title(top,"HDR preview");
        xdg_toplevel_set_fullscreen(top,target->object);
        wl_surface_commit(surface);
        while (!(black && entered) && pump()) {}
        return running && sync() && entered;
    }
    bool show() {
        if (!createBlack()) return !failed;
        waiting=true;
        deadline=std::min(overall,Clock::now()+5s);
        if (!emit("READY 1\n")) return false;
        while (!authorized && pump()) {}
        if (!running) return !failed;
        // Extra barrier: process output changes queued before authorization.
        if (!sync() || !entered) return !failed;
        deadline=overall;
        const int sw=width/2, sh=height/10;
        hdrBuffer=buffer(width,height,Buffer::Hdr);
        sdrBuffer=buffer(sw,sh,Buffer::Sdr);
        if (!hdrBuffer || !sdrBuffer) { stop("pattern allocation failed"); return false; }
        // Allocation may take time; drain events before making the bright
        // source commit. Migration after commit can still occur asynchronously.
        if (!sync() || !entered || Clock::now()>=overall) return false;
        sdrSurface=wl_compositor_create_surface(compositor);
        observeSurface(sdrSurface,this);
        auto *sub=wl_subcompositor_get_subsurface(subcompositor,sdrSurface,surface);
        wl_subsurface_set_position(sub,width/4,height*66/100); // synchronized by default
        sdrColor=wp_color_manager_v1_get_surface(manager,sdrSurface);
        wp_color_management_surface_v1_set_image_description(sdrColor,sdr.object,
                            WP_COLOR_MANAGER_V1_RENDER_INTENT_PERCEPTUAL);
        wl_surface_attach(sdrSurface,sdrBuffer,0,0);
        wl_surface_damage(sdrSurface,0,0,sw,sh);
        wl_surface_commit(sdrSurface);
        // Parent description remains PQ: never present untagged PQ pixels.
        wl_surface_attach(surface,hdrBuffer,0,0);
        wl_surface_damage(surface,0,0,width,height);
        wl_surface_commit(surface);
        if (!sync() || !entered) return !failed;
        shown=true;
        if (!emit("SHOWN 1\n")) return false;
        while (pump()) {}
        return !failed;
    }
};

} // namespace

int main(int argc,char **argv)
{
    if constexpr (std::endian::native != std::endian::little) return 2;
    auto options=parse(argc,argv);
    if (!options) {
        std::fputs("Usage: cutefish-hdr-preview --output NAME --peak NITS --sdr-white NITS\n",stderr);
        return 2;
    }
    // Only launched by a parent using the private stdin/stdout protocol.
    // Nonblocking pipes guarantee that EOF/STOP and deadlines remain useful.
    std::signal(SIGPIPE,SIG_IGN);
    for (int fd : {STDIN_FILENO,STDOUT_FILENO}) {
        const int flags=fcntl(fd,F_GETFL);
        if (flags<0 || fcntl(fd,F_SETFL,flags|O_NONBLOCK)<0) return 2;
    }
    Preview preview(std::move(*options));
    return preview.connect() && preview.show() ? 0 : 1;
}
