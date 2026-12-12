#define _GNU_SOURCE
#include "workers/terrain/terrain_mapper.h"
#include "workers/terrain/terrain_cache.h"
#include "workers/people/person_distance.h"
#include "sources/video_input.h"
#include "sources/camera_grid.h"
#include "sensors/gps_caption.h"
#include "rendering/image_overlay.h"
#include "rendering/studio_base.h"
#include "frame_rate.h"
#include <gio/gio.h>
#include <json-c/json.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <zlib.h>
#ifndef G_OS_WIN32
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>
#endif
#ifdef G_OS_WIN32
#include <windows.h>
#include "platform/windows/windows_controls.h"
#endif

/* All timestamps are CLOCK_MONOTONIC. Immutable snapshots let slow consumers
 * drop frames without holding a lock through decode, inference or a socket write. */
typedef struct {
    GBytes *bytes;
    double at,source_at;
    uint64_t capture_epoch,capture_sequence,base_generation;
    char base_instance[33];
    bool base_tag;
} Sample;
static GMutex lock;
static GCond frame_changed;
static uint64_t render_requests;
static Sample raw,display,labels,analytics;
static Sample analytics_profiles[8];
static Sample analytics_rgb_profiles[8];
static gint profile_viewers[8],profile_stream_viewers;
static gint profile_rgb_viewers[8];
static gint analytics_viewers;
static uint64_t generation,people_updates;
static uint64_t scene_updates,rendered_update;
static uint64_t native_render_calls,native_same_raw_calls;
static VideoProfileJpegStats native_profile_stats;
static unsigned native_profile_mask;
static unsigned native_rgb_profile_mask;
static uint64_t native_rgb_profile_frames,native_rgb_profile_bytes;
static double people_ms,people_render_ms,frame_render_ms,scene_ms,scene_cpu_ms;
static unsigned scene_mask;
static uint64_t capture_epoch;
/* Monotonic grid timestamps. Capture, render and HTTP threads use lock. */
static double grid_oldest_at,grid_refresh_until,grid_oldest_ms;
static uint64_t capture_sequence,display_capture_count,display_capture_sequence,display_generation;
static uint64_t base_delivered_epoch,base_delivered_sequence;
static bool base_delivered;
static double base_arrivals[120];
static size_t base_arrival_count;
static char base_timing_owner[33];
static uint64_t base_timing_epoch,base_timing_sequence;
static unsigned base_timing_profile;
static bool base_timing_seen;
static bool scene_pending;
static double people_at,boxes[400][5];
static unsigned nboxes;
static double render_period,output_period;

static const char *settings_path(void) {
    const char *path = getenv("VIDEO_COMPOSER_SETTINGS");
    return path && *path ? path : "settings.conf";
}

static char *worker_path(const char *variable, const char *filename) {
    const char *configured = getenv(variable);
    if (configured && *configured) return g_strdup(configured);
#ifdef G_OS_WIN32
    char *name = g_str_has_suffix(filename, ".exe") ? g_strdup(filename) : g_strconcat(filename, ".exe", NULL);
#else
    char *name = g_strdup(filename);
#endif
    char *directory = g_get_current_dir();
    char *path = g_build_filename(directory, name, NULL);
    g_free(directory);
    g_free(name);
    return path;
}

/* MQTT changes and the compositor read this shared file for live controls. */
static char *string_setting(const char *key, const char *fallback) {
    FILE *f=fopen(settings_path(),"r"); if(!f)return g_strdup(fallback);
    char line[256], prefix[128]; snprintf(prefix,sizeof prefix,"%s=",key);
    char *value=NULL;
    while(fgets(line,sizeof line,f)) if(!strncmp(line,prefix,strlen(prefix))) {
        line[strcspn(line,"\r\n")]=0;
        if(line[strlen(prefix)]) value=g_strdup(line+strlen(prefix));
        break;
    }
    fclose(f); return value?value:g_strdup(fallback);
}
static long port_setting(const char *key, long fallback) {
    char *value=string_setting(key,""); char *end=NULL;
    long port=strtol(value,&end,10);
    bool valid=*value && end!=value && !*end && port>=1 && port<=65535;
    g_free(value); return valid?port:fallback;
}
static bool person_tracker_enabled(void) {
    FILE *f=fopen(settings_path(),"r"); if(!f)return true;
    char line[128]; bool enabled=true;
    while(fgets(line,sizeof line,f)) if(!strncmp(line,"person_tracker_enabled=",23)) {enabled=!strncmp(line+23,"on",2);break;}
    fclose(f); return enabled;
}
static bool segmentation_enabled(void) {
    FILE *f=fopen(settings_path(),"r"); if(!f)return false;
    char line[128]; bool enabled=false;
    while(fgets(line,sizeof line,f)) if(!strncmp(line,"segmentation_enabled=",21)) {enabled=!strncmp(line+21,"on",2);break;}
    fclose(f); return enabled;
}
/* An explicit per-object terrain view owns analysis demand without changing
 * the global drawing preference. Profile bits are motion=1,terrain=2,people=4. */
static bool terrain_analysis_needed(void) {
    if(segmentation_enabled())return true;
    if(studio_base_demand(g_get_monotonic_time()/1e6)&0xccu)return true;
    for(unsigned profile=0;profile<8;profile++)
        if((profile&2u) && (g_atomic_int_get(&profile_viewers[profile])>0 ||
                           g_atomic_int_get(&profile_rgb_viewers[profile])>0))return true;
    return false;
}
static double person_distance_scale(void) {
    char *text = string_setting("person_distance_scale_px_m", "1000");
    char *end = NULL;
    double scale = g_ascii_strtod(text, &end);
    bool valid = end != text && !*end && isfinite(scale) && scale > 0.0;
    g_free(text);
    return valid ? scale : 1000.0;
}
static bool read_setting_int(const char *value, int minimum, int maximum, int *result) {
    char *end = NULL;
    long parsed = strtol(value, &end, 10);
    if (end == value || (*end && *end != '\n' && *end != '\r') || parsed < minimum || parsed > maximum)
        return false;
    *result = (int)parsed;
    return true;
}

static void terrain_controls(int redraw[4], int minimum_light[4]) {
    int legacy_sensitivity = 5;
    bool redraw_set[4] = {false, false, false, false};
    FILE *file = fopen(settings_path(), "r");
    for (int q = 0; q < 4; ++q) { redraw[q] = 5; minimum_light[q] = 20; }
    if (!file) return;

    char line[128];
    while (fgets(line, sizeof line, file)) {
        char *equals = strchr(line, '=');
        if (!equals) continue;
        *equals++ = '\0';
        if (!strcmp(line, "scene_sensitivity"))
            read_setting_int(equals, 1, 10, &legacy_sensitivity);
        for (int q = 0; q < 4; ++q) {
            char key[48];
            snprintf(key, sizeof key, "terrain_redraw_sensitivity_q%d", q + 1);
            if (!strcmp(line, key) && read_setting_int(equals, 1, 10, &redraw[q]))
                redraw_set[q] = true;
            snprintf(key, sizeof key, "terrain_minimum_light_q%d", q + 1);
            if (!strcmp(line, key)) read_setting_int(equals, 0, 255, &minimum_light[q]);
        }
    }
    fclose(file);
    for (int q = 0; q < 4; ++q) if (!redraw_set[q]) redraw[q] = legacy_sensitivity;
}
static double now(void) { return g_get_monotonic_time()/1000000.; }
#ifdef G_OS_WIN32
static void close_pacing_timer(gpointer timer) { if(timer)CloseHandle((HANDLE)timer); }
static GPrivate pacing_timer=G_PRIVATE_INIT(close_pacing_timer);
#endif
static void pace(double end) {
    double remaining=end-now();
    if(!isfinite(remaining) || remaining<=0)return;
    /* Every caller requests at most one second. Keep conversion and waits
     * bounded even if a future caller supplies a malformed deadline. */
    remaining=MIN(remaining,1.0);
#ifdef G_OS_WIN32
    HANDLE timer=(HANDLE)g_private_get(&pacing_timer);
    if(!timer) {
        timer=CreateWaitableTimerExW(NULL,NULL,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                    TIMER_MODIFY_STATE|SYNCHRONIZE);
        if(!timer)timer=CreateWaitableTimerW(NULL,FALSE,NULL);
        if(timer)g_private_set(&pacing_timer,timer);
    }
    LARGE_INTEGER due;due.QuadPart=-(LONGLONG)ceil(remaining*10000000.0);
    const DWORD timeout=(DWORD)ceil(remaining*1000.0)+100;
    if(timer && SetWaitableTimer(timer,&due,0,NULL,NULL,FALSE)) {
        if(WaitForSingleObject(timer,timeout)==WAIT_OBJECT_0)return;
        CancelWaitableTimer(timer);
    }
    remaining=MIN(end-now(),1.0);
#endif
    if(remaining>0)g_usleep((gulong)ceil(remaining*1000000.0));
}
static void put(Sample *s,GBytes *bytes,double at) {
    g_clear_pointer(&s->bytes,g_bytes_unref);
    memset(s,0,sizeof *s);s->bytes=bytes;s->at=at;
    g_cond_broadcast(&frame_changed);
}
static Sample copy(const Sample *s) {Sample value=*s;if(value.bytes)g_bytes_ref(value.bytes);return value;}
static Sample latest(const Sample *s) { g_mutex_lock(&lock);Sample v=copy(s);g_mutex_unlock(&lock);return v; }
/* Producers retain only their latest sample. Waiting consumers wake immediately
 * on delivery; the timeout checks disconnects/expiry, not a presentation rate. */
static Sample next_sample(const Sample *s,double previous) {
    const gint64 until=g_get_monotonic_time()+100*G_TIME_SPAN_MILLISECOND;
    g_mutex_lock(&lock);
    while((!s->bytes || s->at==previous) && g_cond_wait_until(&frame_changed,&lock,until)) {}
    Sample value=copy(s);g_mutex_unlock(&lock);return value;
}
static void request_render(void) {
    g_mutex_lock(&lock);render_requests++;g_cond_broadcast(&frame_changed);g_mutex_unlock(&lock);
}
static void release(Sample *s) {g_clear_pointer(&s->bytes,g_bytes_unref);}
static GBytes *owned(unsigned char *buf,size_t n) {return g_bytes_new_with_free_func(buf,n,free,buf);}
static void base_timing_scope(const StudioBaseSnapshot *base,uint64_t epoch) {
    const char *owner=studio_base_snapshot_owner(base);
    const unsigned profile=studio_base_snapshot_profile(base);
    if(strcmp(base_timing_owner,owner) || base_timing_epoch!=epoch || base_timing_profile!=profile) {
        g_strlcpy(base_timing_owner,owner,sizeof base_timing_owner);
        base_timing_epoch=epoch;base_timing_profile=profile;base_arrival_count=0;base_timing_seen=false;
    }
}

typedef struct { GSubprocess *process; GInputStream *rd; GOutputStream *wr; bool (*wanted)(void); } Worker;
/* Workers use a small binary protocol on stdin/stdout so frames never need temp files. */
static double worker_cpu_ms(const Worker *w) {
#ifdef G_OS_WIN32
    const char *identifier=w->process?g_subprocess_get_identifier(w->process):NULL;
    if(!identifier)return -1;
    char *end=NULL;
    unsigned long id=strtoul(identifier,&end,10);
    if(end==identifier || *end || id>MAXDWORD)return -1;
    HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,(DWORD)id);
    if(!process)return -1;
    FILETIME created,exited,kernel,user;
    BOOL ok=GetProcessTimes(process,&created,&exited,&kernel,&user);
    CloseHandle(process);
    if(!ok)return -1;
    ULARGE_INTEGER kernel_ticks={.LowPart=kernel.dwLowDateTime,.HighPart=kernel.dwHighDateTime};
    ULARGE_INTEGER user_ticks={.LowPart=user.dwLowDateTime,.HighPart=user.dwHighDateTime};
    return (kernel_ticks.QuadPart+user_ticks.QuadPart)/10000.0;
#else
    const char *id=w->process?g_subprocess_get_identifier(w->process):NULL;
    clockid_t clock;
    struct timespec value;
    if(!id || clock_getcpuclockid((pid_t)strtol(id,NULL,10),&clock)!=0 ||
       clock_gettime(clock,&value)!=0) return -1;
    return 1000.*value.tv_sec+value.tv_nsec/1e6;
#endif
}
static Worker spawn(const char *const argv[],bool input) {
    GSubprocessFlags flags=G_SUBPROCESS_FLAGS_STDOUT_PIPE|(input?G_SUBPROCESS_FLAGS_STDIN_PIPE:0);
    GError *err=NULL; Worker w={0};
    w.process=g_subprocess_newv(argv,flags,&err);
    if(!w.process) {g_printerr("start %s: %s\n",argv[0],err->message);g_error_free(err);return w;}
    w.rd=g_subprocess_get_stdout_pipe(w.process);
    if(input) w.wr=g_subprocess_get_stdin_pipe(w.process);
    return w;
}
static void stop(Worker *w) {
    if(w->process) {g_subprocess_force_exit(w->process);g_subprocess_wait(w->process,NULL,NULL);g_object_unref(w->process);w->process=NULL;}
}
static Worker local_worker(const char *variable, const char *filename) {
    char *command = worker_path(variable, filename);
    const char *args[]={command,NULL};
    Worker worker = spawn(args,true);
    g_free(command);
    return worker;
}
static ssize_t transfer(GSocket *socket,void *buf,size_t n,bool send,double until) {
    if(!socket) return -1;
    while(now()<until) {
        GError *error=NULL;
        GIOCondition condition=send?G_IO_OUT:G_IO_IN;
        gint64 remaining=(gint64)((until-now())*G_USEC_PER_SEC);
        if(!g_socket_condition_timed_wait(socket,condition,remaining,NULL,&error)) {
            g_clear_error(&error);
            break;
        }
        gssize amount=send?g_socket_send(socket,buf,n,NULL,&error):g_socket_receive(socket,buf,n,NULL,&error);
        if(amount<0 && error && g_error_matches(error,G_IO_ERROR,G_IO_ERROR_WOULD_BLOCK)) {
            g_clear_error(&error);
            continue;
        }
        g_clear_error(&error);
        return amount;
    }
    return -1;
}
static bool exact(GSocket *socket,void *buf,size_t n,bool send,double until) {
    unsigned char *p=buf;
    while(n) {ssize_t m=transfer(socket,p,n,send,until);if(m<=0)return false;p+=m;n-=m;}
    return true;
}
typedef struct { GMainLoop *loop; GAsyncResult *result; } WorkerIo;
static void worker_io_done(GObject *source, GAsyncResult *result, gpointer context) {
    WorkerIo *io = context;
    io->result = g_object_ref(result);
    (void)source;
    g_main_loop_quit(io->loop);
}
typedef struct {GCancellable *cancel;Worker *worker;double until;} WorkerCancellation;
static gboolean cancel_worker_io(gpointer context) {
    WorkerCancellation *state=context;
    if(!state->worker->wanted || now()>=state->until || !state->worker->wanted()) {
        g_cancellable_cancel(state->cancel);return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
}
static ssize_t worker_transfer(Worker *worker, void *buf, size_t size, bool send, double until) {
    GObject *stream = send ? G_OBJECT(worker->wr) : G_OBJECT(worker->rd);
    if (!stream || until <= now() || (worker->wanted && !worker->wanted())) return -1;
    GMainContext *context = g_main_context_new();
    g_main_context_push_thread_default(context);
    GMainLoop *loop = g_main_loop_new(context, FALSE);
    GCancellable *cancel = g_cancellable_new();
    guint interval=MAX(1,(guint)((until-now())*1000));
    if(worker->wanted)interval=MIN(interval,100);
    GSource *timer = g_timeout_source_new(interval);
    WorkerCancellation cancellation={cancel,worker,until};
    g_source_set_callback(timer, cancel_worker_io, &cancellation, NULL);
    g_source_attach(timer, context);
    WorkerIo io = {loop, NULL};
    if (send)
        g_output_stream_write_async(G_OUTPUT_STREAM(stream), buf, size, G_PRIORITY_DEFAULT,
                                    cancel, worker_io_done, &io);
    else
        g_input_stream_read_async(G_INPUT_STREAM(stream), buf, size, G_PRIORITY_DEFAULT,
                                  cancel, worker_io_done, &io);
    g_main_loop_run(loop);
    g_source_destroy(timer);
    g_source_unref(timer);
    ssize_t amount = -1;
    if (io.result) {
        GError *error = NULL;
        gssize result = send ? g_output_stream_write_finish(G_OUTPUT_STREAM(stream), io.result, &error) :
                               g_input_stream_read_finish(G_INPUT_STREAM(stream), io.result, &error);
        if (!error) amount = result;
        g_clear_error(&error);
        g_object_unref(io.result);
    }
    g_object_unref(cancel);
    g_main_loop_unref(loop);
    g_main_context_pop_thread_default(context);
    g_main_context_unref(context);
    return amount;
}
static bool worker_exact(Worker *worker, void *buf, size_t size, bool send, double until) {
    unsigned char *cursor = buf;
    while (size) {
        ssize_t amount = worker_transfer(worker, cursor, size, send, until);
        if (amount <= 0) return false;
        cursor += amount;
        size -= (size_t)amount;
    }
    return true;
}
static bool request(Worker *w,GBytes *frame,int mask,double until) {
    gsize n=0;const void *data=frame?g_bytes_get_data(frame,&n):NULL;
    uint32_t length=GUINT32_TO_BE((uint32_t)n);uint8_t selection=(uint8_t)mask;
    return n<=12*1024*1024 && worker_exact(w,&length,4,true,until) &&
           (mask<0 || worker_exact(w,&selection,1,true,until)) && worker_exact(w,(void*)data,n,true,until);
}
static gboolean skip_char(char **p,char c) {
    while(g_ascii_isspace(**p)) ++*p;
    if(**p!=c)return FALSE;
    ++*p;return TRUE;
}
static int parse_boxes(char *p,double out[][5]) {
    if(!skip_char(&p,'[')) return -1;
    int n=0;
    if(!skip_char(&p,']')) for(;;) {
        if(n==400 || !skip_char(&p,'[')) return -1;
        for(int j=0;j<5;j++) {
            char *end;
            double v=g_ascii_strtod(p,&end);
            if(end==p || !isfinite(v) || v<0 || v>1) return -1;
            out[n][j]=v;p=end;
            if(!skip_char(&p,j==4?']':',')) return -1;
        }
        if(out[n][0]>=out[n][2] || out[n][1]>=out[n][3] || out[n][4]<NANODET_MIN_SCORE) return -1;
        n++;
        if(skip_char(&p,']'))break;
        if(!skip_char(&p,','))return -1;
    }
    while(g_ascii_isspace(*p))p++;
    return *p?-1:n;
}
static int people_reply(Worker *w,double until,double out[][5]) {
    char line[65536]; size_t used=0;
    while(used<sizeof line-1) {
        ssize_t n=worker_transfer(w,line+used,sizeof line-1-used,false,until);
        if(n<=0)return -1;
        if(memchr(line+used,'\0',n)) return -1;
        used+=n;
        if(line[used-1]=='\n') {line[used]='\0';return parse_boxes(line,out);}
    }
    return -1;
}
/* NanoDet receives each new raw composite once per second and returns normalized boxes. */
static gpointer detect(gpointer unused) {
    (void)unused;
    for(;;) {
        if(!person_tracker_enabled()) {
            g_mutex_lock(&lock);people_at=0;nboxes=0;g_mutex_unlock(&lock);
            g_usleep(250000);continue;
        }
        Worker w=local_worker("VIDEO_COMPOSER_PEOPLE_WORKER", "nanodet-people");
        double found[400][5],previous=0,until=now()+80;
        bool ok=request(&w,NULL,-1,until) && people_reply(&w,until,found)==0;
        while(ok && person_tracker_enabled()) {
            double start=now();
            g_mutex_lock(&lock);Sample f=copy(&raw);uint64_t epoch=capture_epoch;g_mutex_unlock(&lock);
            if(!f.bytes || f.at==previous || start-f.at>=2.5) {release(&f);g_usleep(100000);continue;}
            previous=f.at;
            ok=request(&w,f.bytes,-1,start+5);
            int n=ok?people_reply(&w,start+5,found):-1;ok=n>=0;
            if(ok) {
                g_mutex_lock(&lock);
                if(epoch==capture_epoch && raw.bytes) {
                    memcpy(boxes,found,(size_t)n*sizeof boxes[0]);people_at=f.at;nboxes=n;people_updates++;
                    people_ms=(now()-f.at)*1000;
                    g_cond_broadcast(&frame_changed);
                }
                g_mutex_unlock(&lock);
            }
            release(&f);pace(start+1.0);  /* One full four-camera sweep per second. */
        }
        stop(&w);
        g_mutex_lock(&lock);people_at=0;nboxes=0;g_mutex_unlock(&lock);
        g_usleep(3000000);
    }
    return NULL;
}
static void publish_grid(const unsigned char *jpeg,size_t size,unsigned active,double oldest_at) {
    static unsigned previous;
    GBytes *frame=jpeg?g_bytes_new(jpeg,size):NULL;
    g_mutex_lock(&lock);
    grid_oldest_at=oldest_at;
    if(previous!=active) {
        grid_refresh_until=active?now()+1.5:0;
        grid_oldest_ms=0;
        // Invalidate in-flight detections when a camera expires or returns.
        previous=active;
        generation++;capture_epoch++;
        studio_base_invalidate("capture_epoch_changed");base_arrival_count=0;
        if(display.base_tag)put(&display,NULL,0);
        put(&labels,NULL,0);put(&analytics,NULL,0);
        for(unsigned i=0;i<8;i++){put(&analytics_profiles[i],NULL,0);put(&analytics_rgb_profiles[i],NULL,0);}
        scene_pending=false;people_at=0;nboxes=0;
    }
    put(&raw,frame,frame?now():0);
    if(frame){raw.capture_sequence=++capture_sequence;raw.capture_epoch=capture_epoch;}
    if(scene_pending && labels.bytes)labels.at=raw.at;
    g_mutex_unlock(&lock);
}

static gpointer capture_grid(gpointer unused) {
    (void)unused;
    video_grid_run(render_period,publish_grid);
    return NULL;
}

/* Keep the newest raw frame; motion, people, and scene workers each read their own copy. */
static gpointer capture(gpointer unused) {
    (void)unused;
    for(;;) {
        VideoInput *f=video_input_open_raw();
        if(f) {
            unsigned char *buf;size_t n;
            while(video_input_read_jpeg(f,&buf,&n)==0) {
                g_mutex_lock(&lock);
                put(&raw,owned(buf,n),now());
                raw.capture_sequence=++capture_sequence;raw.capture_epoch=capture_epoch;
                if(scene_pending && labels.bytes)labels.at=raw.at;
                g_mutex_unlock(&lock);
            }
            video_input_close(f);
        }
        g_mutex_lock(&lock);put(&raw,NULL,0);put(&labels,NULL,0);put(&analytics,NULL,0);
        for(unsigned i=0;i<8;i++){put(&analytics_profiles[i],NULL,0);put(&analytics_rgb_profiles[i],NULL,0);}
        generation++;capture_epoch++;
        studio_base_invalidate("capture_epoch_changed");base_arrival_count=0;
        if(display.base_tag)put(&display,NULL,0);
        scene_pending=false;people_at=0;nboxes=0;g_mutex_unlock(&lock);
        g_usleep(2000000);
    }
    return NULL;
}
static bool unpack(uint8_t *out,size_t size,const void *in,size_t len) {
    uLongf n=size;uLong used=len;
    return uncompress2(out,&n,in,&used)==Z_OK && n==size && used==len;
}
static bool publish(TerrainMapper *mapper,double at,uint64_t epoch) {
    g_mutex_lock(&lock);
    bool ok=terrain_analysis_needed() && capture_epoch==epoch && raw.bytes && now()-raw.at<=2;
    if(ok){put(&labels,g_bytes_new(mapper->snapshot.labels,ALL_MAPS),at);generation++;}
    g_mutex_unlock(&lock);return ok;
}
/* Compare small views every cycle, but call Fast-SCNN only when a quadrant qualifies.
 * The previous scene map stays available while the threshold is being evaluated. */
static gpointer segment(gpointer unused) {
    (void)unused;
    TerrainMapper *mapper=g_new0(TerrainMapper,1);
    TerrainCache *cache=terrain_cache_new();
    if(!cache)g_error("Cannot allocate Terrain Mapper cache");
    unsigned char *views=g_malloc(4*NVIEW),*map=g_malloc(ALL_MAPS);
    Worker w={0};
    for(;;) {
        double start=now();
        if(!terrain_analysis_needed()) {
            stop(&w);
            g_mutex_lock(&lock);
            if(labels.bytes){put(&labels,NULL,0);generation++;}
            scene_pending=false;g_mutex_unlock(&lock);
            mapper->ready=false;g_usleep(250000);continue;
        }
        g_mutex_lock(&lock);Sample f=copy(&raw);uint64_t epoch=capture_epoch;
        if(!labels.bytes)mapper->ready=false;
        g_mutex_unlock(&lock);
        if(!f.bytes || start-f.at>2) {release(&f);mapper->ready=false;g_usleep(100000);continue;}
        gsize n;const uint8_t *jpeg=g_bytes_get_data(f.bytes,&n);
        if(video_scene_views(jpeg,n,NULL,0,0,views)!=0) {release(&f);pace(start+1);continue;}
        const SceneSnapshot *saved=terrain_cache_get(cache);
        if(!mapper->ready && saved && terrain_mapper_restore(mapper,saved,views,start) && publish(mapper,f.at,epoch))
            g_message("Restored Terrain Mapper maps from RAM (%.1f s old)",start-saved->saved_at);
        int redraw[4],minimum_light[4];
        terrain_controls(redraw,minimum_light);
        unsigned mask=terrain_mapper_request(mapper,views,start,redraw,minimum_light);
        if(!mask) {
            g_mutex_lock(&lock);if(labels.bytes)labels.at=f.at;g_mutex_unlock(&lock);
            release(&f);pace(start+1);continue;
        }
        bool cold=!w.process;
        if(cold){w=local_worker("VIDEO_COMPOSER_SCENE_WORKER", "fastscnn-scene");w.wanted=terrain_analysis_needed;}
        double cpu_start=cold?0:worker_cpu_ms(&w);
        g_mutex_lock(&lock);scene_pending=(epoch==capture_epoch);g_mutex_unlock(&lock);
        double until=now()+(cold?90:15);
        uint32_t net_size=0;
        bool ok=request(&w,f.bytes,(int)mask,until) && worker_exact(&w,&net_size,4,false,until);
        size_t size=GUINT32_FROM_BE(net_size);
        if(ok && size && size<=4*1024*1024) {
            uint8_t *body=g_malloc(size);
            ok=worker_exact(&w,body,size,false,until) && unpack(map,ALL_MAPS,body,size);
            g_free(body);
            for(size_t j=0;ok && j<ALL_MAPS;j++) if(map[j]>=65) ok=false;
        } else ok=false;
        g_mutex_lock(&lock);scene_pending=false;bool same_source=(epoch==capture_epoch);g_mutex_unlock(&lock);
        if(ok && same_source && now()-f.at<=10) {
            terrain_mapper_apply(mapper,views,map,mask,minimum_light,start);
            if(publish(mapper,f.at,epoch)) {
                double cpu_end=worker_cpu_ms(&w);
                g_mutex_lock(&lock);scene_updates++;scene_ms=(now()-f.at)*1000;scene_mask=mask;
                scene_cpu_ms=cpu_end>=cpu_start && cpu_start>=0?cpu_end-cpu_start:-1;
                g_mutex_unlock(&lock);
                terrain_cache_store(cache,&mapper->snapshot);
            }
        } else if(!ok) {
            const bool needed=terrain_analysis_needed();
            if(needed)g_printerr("Scene worker disconnected; reconnecting\n");
            stop(&w);if(needed)g_usleep(2000000);
        }
        release(&f);pace(start+1);
    }
    return NULL;
}
/* Render every current raw frame over the latest cached scene labels and detections. */
static gpointer render(gpointer unused) {
    (void)unused;
    void *renderer=video_renderer_new();
    if(!renderer) g_error("Cannot initialize native renderer");
    double previous_raw=-1;
    uint64_t previous_map=UINT64_MAX,previous_people=UINT64_MAX,previous_request=UINT64_MAX;
    for(;;) {
        g_mutex_lock(&lock);
        /* Raw delivery, inference updates and overlay edits trigger rendering.
         * The one-second maintenance deadline refreshes captions and expiries
         * when input is idle; it never delays a newly delivered frame. */
        const gint64 maintenance=g_get_monotonic_time()+G_TIME_SPAN_SECOND;
        while(raw.at==previous_raw && generation==previous_map &&
              people_updates==previous_people && render_requests==previous_request &&
              g_cond_wait_until(&frame_changed,&lock,maintenance)) {}
        studio_base_expire(now());
        double start=now(),found[400][5];
        Sample f=copy(&raw),m=copy(&labels);uint64_t gen=generation,epoch=capture_epoch;
        const uint64_t request_epoch=render_requests;
        const uint64_t base_revision=studio_base_revision();
        StudioBaseSnapshot *base=studio_base_acquire(start,epoch);
        const double oldest_at=grid_oldest_at;
        const bool same_raw=(raw.at==previous_raw);
        previous_raw=raw.at;previous_map=generation;
        previous_people=people_updates;previous_request=render_requests;
        double source_at=people_at;
        uint64_t update=people_updates;
        unsigned count=person_tracker_enabled() && start-source_at<2.5?nboxes:0;
        memcpy(found,boxes,count*sizeof found[0]);g_mutex_unlock(&lock);
        GBytes *result=NULL,*clean_result=NULL;uint8_t *buf=NULL,*clean=NULL;size_t len=0,clean_len=0;
        bool valid_render=false;int render_status=-1;
        VideoProfileJpegStats profile_stats;
        unsigned requested=0;unsigned char *variants[8]={0};size_t variant_lens[8]={0};
        unsigned rgb_requested=0;unsigned char *rgb_variants[8]={0};size_t rgb_lens[8]={0};
        for(unsigned i=0;i<8;i++)if(g_atomic_int_get(&profile_viewers[i])>0)requested|=1u<<i;
        for(unsigned i=0;i<8;i++)if(g_atomic_int_get(&profile_rgb_viewers[i])>0)rgb_requested|=1u<<i;
        if(f.bytes && start-f.at<=2) {
            gsize n;const uint8_t *jpeg=g_bytes_get_data(f.bytes,&n);
            const uint8_t *classes=m.bytes?g_bytes_get_data(m.bytes,NULL):NULL;
            char caption[96];
            gps_caption_text(caption,sizeof caption);
            video_renderer_caption(renderer,caption);
            const bool want_analytics=g_atomic_int_get(&analytics_viewers)>0;
            int status=base?
                video_render_profiles_base(renderer,jpeg,n,classes,gen,&found[0][0],count,&buf,&len,
                    want_analytics?&clean:NULL,want_analytics?&clean_len:NULL,requested,variants,variant_lens,
                    rgb_requested,rgb_variants,rgb_lens,base):rgb_requested?
                video_render_profiles_rgb(renderer,jpeg,n,classes,gen,&found[0][0],count,&buf,&len,
                    want_analytics?&clean:NULL,want_analytics?&clean_len:NULL,requested,variants,variant_lens,
                    rgb_requested,rgb_variants,rgb_lens):
                video_render_profiles(renderer,jpeg,n,classes,gen,&found[0][0],count,&buf,&len,
                    want_analytics?&clean:NULL,want_analytics?&clean_len:NULL,requested,variants,variant_lens);
            render_status=status;
            if(status==0) {
                valid_render=true;
                result=owned(buf,len);
                if(clean)clean_result=owned(clean,clean_len);
            } else if(!base)result=g_bytes_ref(f.bytes);
        } else {
            video_renderer_reset(renderer);
            if(video_unavailable(&buf,&len)==0)result=owned(buf,len);
        }
        /* The adapter belongs to this thread. HTTP readers get only a numeric
         * value snapshot under lock, never concurrent access to its renderer. */
        video_renderer_profile_jpeg_stats(renderer,&profile_stats);
        double rendered=now();
        g_mutex_lock(&lock);
        native_profile_stats=profile_stats;
        native_profile_mask=requested;
        native_rgb_profile_mask=rgb_requested;
        if(valid_render) {
            native_render_calls++;
            if(same_raw)native_same_raw_calls++;
        }
        const bool current_source=epoch==capture_epoch && raw.bytes && rendered-f.at<=2;
        if(base) {
            if(studio_base_snapshot_current(base,rendered,epoch) && request_epoch==render_requests && current_source) {
                if(valid_render && result) {
                    put(&display,result,rendered);result=NULL;
                    display.base_tag=true;display.source_at=f.at;
                    display.capture_epoch=epoch;display.capture_sequence=f.capture_sequence;
                    display.base_generation=studio_base_snapshot_generation(base);
                    g_strlcpy(display.base_instance,studio_base_snapshot_instance(base),sizeof display.base_instance);
                    display_capture_sequence=f.capture_sequence;display_generation=display.base_generation;
                    base_timing_scope(base,epoch);
                    if(!base_delivered || base_delivered_epoch!=epoch || base_delivered_sequence!=f.capture_sequence) {
                        if(display_capture_count!=UINT64_MAX)display_capture_count++;
                        base_delivered=true;base_delivered_epoch=epoch;base_delivered_sequence=f.capture_sequence;
                    }
                    if(!base_timing_seen || base_timing_sequence!=f.capture_sequence) {
                        if(base_arrival_count==G_N_ELEMENTS(base_arrivals)) {
                            memmove(base_arrivals,base_arrivals+1,(G_N_ELEMENTS(base_arrivals)-1)*sizeof base_arrivals[0]);
                            base_arrival_count--;
                        }
                        base_arrivals[base_arrival_count++]=rendered;
                        base_timing_seen=true;base_timing_sequence=f.capture_sequence;
                    }
                } else if(render_status<0) {
                    studio_base_invalidate(render_status==-2?"frame_limit":"render_failed");
                    if(display.base_tag)put(&display,NULL,0);
                    render_requests++;g_cond_broadcast(&frame_changed);
                }
            }
            if(!current_source && studio_base_snapshot_current(base,rendered,capture_epoch)) {
                studio_base_invalidate("source_unavailable");
                if(result && request_epoch==render_requests && epoch==capture_epoch) {
                    put(&display,result,rendered);result=NULL;
                } else if(display.base_tag)put(&display,NULL,0);
            }
            if(result)g_bytes_unref(result);
        } else {
            // A decoded legacy result started before an accepted base-plan
            // transaction must not overwrite its display state afterward.
            const bool base_disabled=g_strcmp0(g_getenv("VIDEO_COMPOSER_STUDIO_BASE"),"1")!=0;
            if((base_disabled || (!studio_base_demand(rendered) &&
                base_revision==studio_base_revision())) && epoch==capture_epoch) {
                put(&display,result,rendered);result=NULL;
            }
            if(result)g_bytes_unref(result);
        }
        // Clean-source age is capture age, not encode-completion age. An old
        // source epoch may never repopulate annotations after capture loss.
        if(clean_result && epoch==capture_epoch && raw.bytes && rendered-f.at<=2)
            put(&analytics,clean_result,f.at);
        else {
            if(clean_result)g_bytes_unref(clean_result);
            if(!raw.bytes || epoch!=capture_epoch || rendered-f.at>2)put(&analytics,NULL,0);
        }
        for(unsigned i=0;i<8;i++) {
            const bool wanted=g_atomic_int_get(&profile_viewers[i])>0;
            if(variants[i] && wanted && epoch==capture_epoch && raw.bytes && rendered-f.at<=2) {
                put(&analytics_profiles[i],owned(variants[i],variant_lens[i]),f.at);
                variants[i]=NULL;
            } else if(!wanted || !raw.bytes || epoch!=capture_epoch || rendered-f.at>2) {
                put(&analytics_profiles[i],NULL,0);
            }
            free(variants[i]);
            const bool rgb_wanted=g_atomic_int_get(&profile_rgb_viewers[i])>0;
            if(rgb_variants[i] && rgb_lens[i]==VIDEO_PROFILE_RGB_BYTES && rgb_wanted &&
               epoch==capture_epoch && raw.bytes && rendered-f.at<=2) {
                put(&analytics_rgb_profiles[i],owned(rgb_variants[i],rgb_lens[i]),f.at);
                rgb_variants[i]=NULL;native_rgb_profile_frames++;native_rgb_profile_bytes+=rgb_lens[i];
            } else if(!rgb_wanted || !raw.bytes || epoch!=capture_epoch || rendered-f.at>2) {
                put(&analytics_rgb_profiles[i],NULL,0);
            }
            free(rgb_variants[i]);
        }
        if(f.bytes && start-f.at<=2) {
            frame_render_ms=(rendered-f.at)*1000;
            if(epoch==capture_epoch)
                grid_oldest_ms=oldest_at>0?(rendered-oldest_at)*1000:0;
            if(source_at>0 && start-source_at<2.5 && rendered_update!=update) {
                rendered_update=update;people_render_ms=(rendered-source_at)*1000;
            }
        }
        g_mutex_unlock(&lock);
        studio_base_release(base);
        release(&f);release(&m);
        if(render_period>0)pace(start+render_period);
    }
    return NULL;
}

static void overlay_response(GSocket *sock,int status,const char *body) {
    const char *reason=status==200 ? "OK":status==403 ? "Forbidden":status==413 ? "Payload Too Large":
        status==409 ? "Conflict":status==404 ? "Not Found":status==503 ? "Service Unavailable":"Bad Request";
    char *reply=g_strdup_printf("HTTP/1.0 %d %s\r\nContent-Type: application/json\r\nCache-Control: no-store\r\nX-Overlay-Image-Codecs: png,jpeg\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s",status,reason,strlen(body),body);
    exact(sock,reply,strlen(reply),true,now()+5);g_free(reply);
}
static json_object *base_u64(uint64_t value) {
    char text[32];g_snprintf(text,sizeof text,"%" G_GUINT64_FORMAT,value);
    return json_object_new_string(text);
}
/* Caller holds the publication/capture lock. This endpoint is metadata-only:
 * it never opens a profile stream or counts polling as a source delivery. */
static char *base_state_locked(double at) {
    studio_base_expire(at);
    char *encoded=studio_base_state(at);
    json_object *state=json_tokener_parse(encoded);g_free(encoded);
    if(!state)return g_strdup("{\"error\":\"Native base state unavailable\"}");
    const bool available=raw.bytes && at>=raw.at && at-raw.at<=2;
    json_object *source=json_object_new_object();
    json_object_object_add(source,"capture_epoch",base_u64(capture_epoch));
    json_object_object_add(source,"capture_sequence",base_u64(capture_sequence));
    json_object_object_add(source,"available",json_object_new_boolean(available));
    json_object_object_add(source,"frame_age_ms",raw.bytes?json_object_new_double(MAX(0.,(at-raw.at)*1000)):NULL);
    json_object_object_add(state,"source",source);
    json_object *timing=json_object_new_object();
    json_object *fps=NULL,*interval=NULL,*age=NULL;
    const bool delivered=base_arrival_count>0;
    const double elapsed=delivered?at-base_arrivals[base_arrival_count-1]:0;
    const bool stale=!delivered || elapsed<0 || elapsed>2 || !available || !studio_base_demand(at);
    if(delivered)age=json_object_new_double(MAX(0.,elapsed*1000));
    if(delivered && stale)fps=json_object_new_double(0);
    else if(delivered) {
        size_t first=0;while(first<base_arrival_count && base_arrivals[first]<at-2)first++;
        if(base_arrival_count-first>=2) {
            const double duration=base_arrivals[base_arrival_count-1]-base_arrivals[first];
            const double intervals=(double)(base_arrival_count-first-1);
            if(duration>0){fps=json_object_new_double(intervals/duration);interval=json_object_new_double(duration/intervals*1000);}
        }
    }
    json_object_object_add(timing,"fps",fps);json_object_object_add(timing,"frame_time_ms",interval);
    json_object_object_add(timing,"frame_age_ms",age);json_object_object_add(timing,"stale",json_object_new_boolean(stale));
    json_object_object_add(state,"timing",timing);
    json_object_object_add(state,"display_capture_count",base_u64(display_capture_count));
    json_object_object_add(state,"display_capture_sequence",base_u64(display_capture_sequence));
    json_object_object_add(state,"display_generation",base_u64(display_generation));
    char *result=g_strdup(json_object_to_json_string_ext(state,JSON_C_TO_STRING_PLAIN));json_object_put(state);return result;
}
#ifndef G_OS_WIN32
static bool motion_controls_call(const char *request, json_object **result) {
    static const char path[] = "/run/user/1000/encodedpi-motion-controls.sock";
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return false;
    struct timeval timeout = {.tv_sec = 2};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    memcpy(address.sun_path, path, sizeof path);
    const double deadline = now() + 2;
    if (connect(fd, (struct sockaddr *)&address, sizeof address) != 0) {
        if (errno != EINPROGRESS) { close(fd); return false; }
        struct pollfd connecting = {.fd = fd, .events = POLLOUT};
        int result;
        do { result = poll(&connecting, 1, (int)((deadline - now()) * 1000)); } while (result < 0 && errno == EINTR && now() < deadline);
        int error = 0; socklen_t size = sizeof error;
        if (result <= 0 || getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) != 0 || error) { close(fd); return false; }
    }
    const size_t request_size = strlen(request);
    size_t sent = 0;
    while (sent < request_size) {
        if (now() >= deadline) { close(fd); return false; }
        ssize_t amount = send(fd, request + sent, request_size - sent, MSG_NOSIGNAL);
        if (amount < 0 && errno == EINTR) continue;
        if (amount <= 0) { close(fd); return false; }
        sent += (size_t)amount;
    }
    char buffer[512]; size_t used = 0; bool complete = false;
    while (used < sizeof buffer - 1) {
        int remaining = (int)((deadline - now()) * 1000);
        if (remaining <= 0) break;
        struct pollfd ready = {.fd = fd, .events = POLLIN};
        int result = poll(&ready, 1, remaining);
        if (result < 0 && errno == EINTR) continue;
        if (result <= 0) break;
        ssize_t amount = recv(fd, buffer + used, sizeof buffer - 1 - used, 0);
        if (amount < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        if (amount <= 0) break;
        used += (size_t)amount;
        char *newline = memchr(buffer, '\n', used);
        if (newline) { complete = newline == buffer + used - 1; used = (size_t)(newline - buffer); break; }
    }
    close(fd);
    if (!complete) return false;
    buffer[used] = 0;
    json_object *parsed = json_tokener_parse(buffer), *ok = NULL;
    bool valid = parsed && json_object_is_type(parsed, json_type_object) &&
        json_object_object_get_ex(parsed, "ok", &ok) && json_object_is_type(ok, json_type_boolean) && json_object_get_boolean(ok);
    if (!valid) { if (parsed) json_object_put(parsed); return false; }
    *result = parsed;
    return true;
}

#else
static bool motion_controls_call(const char *request, json_object **result) {
    return windows_motion_controls_call(settings_path(),request,result);
}
#endif

static bool copy_bool(json_object *from, json_object *to, const char *key) {
    json_object *value = NULL;
    if (!json_object_object_get_ex(from, key, &value) || !json_object_is_type(value, json_type_boolean)) return false;
    json_object_object_add(to, key, json_object_new_boolean(json_object_get_boolean(value)));
    return true;
}

static bool control_host_valid(const char *header) {
    char **lines = g_strsplit(header, "\r\n", -1);
    unsigned count = 0; bool valid = false;
    for (size_t i = 1; lines[i] && *lines[i]; ++i) {
        char *colon = strchr(lines[i], ':');
        if (!colon) continue;
        *colon++ = 0;
        if (g_ascii_strcasecmp(lines[i], "Host")) continue;
        ++count; char *value = g_strstrip(colon);
        char *numeric=g_strdup_printf("127.0.0.1:%ld",port_setting("overlay_port",8095));
        char *named=g_strdup_printf("localhost:%ld",port_setting("overlay_port",8095));
        valid=!strcmp(value,numeric) || !strcmp(value,named);
        g_free(numeric);g_free(named);
    }
    g_strfreev(lines);
    return count == 1 && valid;
}

static bool controls_state(json_object *out) {
    json_object *motion = NULL;
    if (!motion_controls_call("{\"op\":\"get\"}\n", &motion)) return false;
    bool valid = copy_bool(motion, out, "motion_contours") &&
        copy_bool(motion, out, "terrain_overlay") && copy_bool(motion, out, "person_overlay");
    json_object_put(motion);
    if (!valid) return false;
    return true;
}

static void controls_http(GSocketConnection *conn,GSocket *sock,const char *header,size_t used,bool get) {
    GSocketAddress *remote = g_socket_connection_get_remote_address(conn, NULL);
    bool local = remote && G_IS_INET_SOCKET_ADDRESS(remote) &&
        g_inet_address_get_is_loopback(g_inet_socket_address_get_address(G_INET_SOCKET_ADDRESS(remote)));
    if (remote) g_object_unref(remote);
    if (!local || !control_host_valid(header)) { overlay_response(sock, 403, "{\"error\":\"Loopback controls only\"}"); return; }
    const char *end = strstr(header, "\r\n\r\n");
    if (!end) { overlay_response(sock, 400, "{\"error\":\"Malformed request\"}"); return; }
    size_t offset = (size_t)(end - header) + 4;
    char **lines = g_strsplit(header, "\r\n", -1);
    bool bad = false, have_length = false, have_type = false, have_transfer = false;
    size_t length = 0;
    for (size_t i = 1; lines[i] && *lines[i]; ++i) {
        char *colon = strchr(lines[i], ':');
        if (!colon) { bad = true; break; }
        *colon++ = 0; char *value = g_strstrip(colon);
        if (!g_ascii_strcasecmp(lines[i], "Transfer-Encoding")) { have_transfer = true; break; }
        if (!g_ascii_strcasecmp(lines[i], "Content-Length")) {
            if (have_length || !*value) { bad = true; break; }
            have_length = true;
            for (const char *p = value; *p; ++p) if (!g_ascii_isdigit(*p)) bad = true;
            if (bad) break;
            guint64 parsed = g_ascii_strtoull(value, NULL, 10);
            if (parsed > 1024) { length = 1025; break; }
            length = (size_t)parsed;
        } else if (!g_ascii_strcasecmp(lines[i], "Content-Type")) {
            if (have_type) { bad = true; break; }
            have_type = true;
            if (g_ascii_strncasecmp(value, "application/json", 16) || (value[16] && value[16] != ';')) bad = true;
        }
    }
    g_strfreev(lines);
    if (length > 1024) { overlay_response(sock, 413, "{\"error\":\"Control request too large\"}"); return; }
    if (bad || have_transfer || (get ? (length != 0 || used != offset) : (!have_length || !have_type || !length || used - offset > length))) {
        overlay_response(sock, 400, "{\"error\":\"Expected bounded JSON control request\"}"); return;
    }
    if (!get) {
        char *body = g_malloc(length + 1); size_t received = used - offset;
        memcpy(body, header + offset, received);
        const double deadline = now() + 3;
        while (received < length) {
            ssize_t amount = transfer(sock, body + received, length - received, false, deadline);
            if (amount <= 0) { g_free(body); return; }
            received += (size_t)amount;
        }
        body[length] = 0;
        json_tokener *tokener = json_tokener_new();
        json_object *request = json_tokener_parse_ex(tokener, body, (int)length), *id = NULL, *enabled = NULL;
        size_t parsed = json_tokener_get_parse_end(tokener);
        while (parsed < length && g_ascii_isspace(body[parsed])) ++parsed;
        bool valid = json_tokener_get_error(tokener) == json_tokener_success && parsed == length && request &&
            json_object_is_type(request, json_type_object) && json_object_object_length(request) == 2 &&
            json_object_object_get_ex(request, "id", &id) && json_object_is_type(id, json_type_string) &&
            json_object_object_get_ex(request, "enabled", &enabled) && json_object_is_type(enabled, json_type_boolean);
        const char *name = valid ? json_object_get_string(id) : "";
        size_t name_length = valid ? (size_t)json_object_get_string_len(id) : 0;
        bool changed = false;
        bool analytics = (name_length == strlen("motion_contours") && !memcmp(name, "motion_contours", name_length)) ||
            (name_length == strlen("terrain_overlay") && !memcmp(name, "terrain_overlay", name_length)) ||
            (name_length == strlen("person_overlay") && !memcmp(name, "person_overlay", name_length));
        if (valid && analytics) {
            const char *escaped = json_object_to_json_string_ext(id, JSON_C_TO_STRING_PLAIN);
            char *command = g_strdup_printf("{\"op\":\"set\",\"id\":%s,\"enabled\":%s}\n", escaped, json_object_get_boolean(enabled) ? "true" : "false");
            json_object *reply = NULL; changed = motion_controls_call(command, &reply);
            if (reply) json_object_put(reply);
            g_free(command);
        }
        if (request) json_object_put(request);
        json_tokener_free(tokener); g_free(body);
        if (!valid) { overlay_response(sock, 400, "{\"error\":\"Invalid control fields\"}"); return; }
        if (!changed) { overlay_response(sock, 503, "{\"error\":\"Control update failed\"}"); return; }
        request_render();
    }
    json_object *state = json_object_new_object();
    bool ready = controls_state(state);
    if (ready) {
        const char *encoded = json_object_to_json_string_ext(state, JSON_C_TO_STRING_PLAIN);
        overlay_response(sock, 200, encoded);
    } else overlay_response(sock, 503, "{\"error\":\"Control state unavailable\"}");
    json_object_put(state);
}

static void overlay_http(GSocketConnection *conn,GSocket *sock,const char *header,size_t used,bool get) {
    GSocketAddress *remote=g_socket_connection_get_remote_address(conn,NULL);
    bool local=remote && G_IS_INET_SOCKET_ADDRESS(remote) &&
        g_inet_address_get_is_loopback(g_inet_socket_address_get_address(G_INET_SOCKET_ADDRESS(remote)));
    if(remote)g_object_unref(remote);
    if(!local) {overlay_response(sock,403,"{\"error\":\"Local overlay access only\"}");return;}
    if(get) {
        char *body=image_overlay_list(now());overlay_response(sock,200,body);g_free(body);return;
    }
    const char *end=strstr(header,"\r\n\r\n");
    if(!end)return;
    const size_t offset=(size_t)(end-header)+4;
    char *headers=g_strndup(header,offset);
    char **lines=g_strsplit(headers,"\r\n",-1);
    bool bad=false,have_length=false,have_type=false;
    size_t length=0;
    for(size_t i=1;lines[i] && *lines[i];i++) {
        char *colon=strchr(lines[i],':');
        if(!colon) {bad=true;break;}
        *colon++=0;char *value=g_strstrip(colon);
        if(!g_ascii_strcasecmp(lines[i],"Transfer-Encoding")) {bad=true;break;}
        if(!g_ascii_strcasecmp(lines[i],"Content-Length")) {
            if(have_length || !*value) {bad=true;break;}
            have_length=true;
            for(const char *p=value;*p;p++)if(!g_ascii_isdigit(*p))bad=true;
            if(bad)break;
            const guint64 parsed=g_ascii_strtoull(value,NULL,10);
            if(parsed>1024*1024) {length=1024*1024+1;break;}
            length=(size_t)parsed;
        } else if(!g_ascii_strcasecmp(lines[i],"Content-Type")) {
            if(have_type) {bad=true;break;}
            have_type=true;
            if(g_ascii_strncasecmp(value,"application/json",16) || (value[16] && value[16]!=';'))bad=true;
        }
    }
    g_strfreev(lines);g_free(headers);
    if(length>1024*1024) {overlay_response(sock,413,"{\"error\":\"Overlay too large\"}");return;}
    if(bad || !have_length || !have_type || !length || used-offset>length) {
        overlay_response(sock,400,"{\"error\":\"Expected bounded JSON body\"}");return;
    }
    char *body=g_malloc(length+1);size_t received=used-offset;
    memcpy(body,header+offset,received);
    const double deadline=now()+5;
    while(received<length) {
        const ssize_t n=transfer(sock,body+received,length-received,false,deadline);
        if(n<=0) {g_free(body);return;}
        received+=(size_t)n;
    }
    body[length]=0;char error[128];
    const int status=image_overlay_apply_serialized(body,length,now(),error,sizeof error,&lock);
    g_free(body);
    if(status==200){
        g_mutex_lock(&lock);
        if(display.base_tag)put(&display,NULL,0);
        render_requests++;g_cond_broadcast(&frame_changed);g_mutex_unlock(&lock);
        overlay_response(sock,status,"{\"ok\":true}");
    }
    else {
        char *reply=g_strdup_printf("{\"error\":\"%s\"}",error);
        overlay_response(sock,status,reply);g_free(reply);
    }
}
static void studio_base_http(GSocketConnection *conn,GSocket *sock,const char *header,size_t used,bool get) {
    GSocketAddress *remote=g_socket_connection_get_remote_address(conn,NULL);
    const bool local=remote && G_IS_INET_SOCKET_ADDRESS(remote) &&
        g_inet_address_get_is_loopback(g_inet_socket_address_get_address(G_INET_SOCKET_ADDRESS(remote)));
    if(remote)g_object_unref(remote);
    if(!local || !control_host_valid(header)) {
        overlay_response(sock,403,"{\"error\":\"Local native-base access only\"}");return;
    }
    if(get) {
        g_mutex_lock(&lock);char *body=base_state_locked(now());g_mutex_unlock(&lock);
        overlay_response(sock,200,body);g_free(body);return;
    }
    const char *end=strstr(header,"\r\n\r\n");if(!end)return;
    const size_t offset=(size_t)(end-header)+4;
    char *headers=g_strndup(header,offset);char **lines=g_strsplit(headers,"\r\n",-1);
    size_t length=0;bool bad=false,have_length=false,have_type=false;
    for(size_t i=1;lines[i] && *lines[i];i++) {
        char *colon=strchr(lines[i],':');if(!colon){bad=true;break;}
        *colon++=0;char *value=g_strstrip(colon);
        if(!g_ascii_strcasecmp(lines[i],"Transfer-Encoding")){bad=true;break;}
        if(!g_ascii_strcasecmp(lines[i],"Content-Length")) {
            if(have_length || !*value){bad=true;break;}have_length=true;
            for(const char *p=value;*p;p++)if(!g_ascii_isdigit(*p))bad=true;
            if(bad)break;
            const guint64 amount=g_ascii_strtoull(value,NULL,10);
            if(amount>STUDIO_BASE_MAX_BODY){length=STUDIO_BASE_MAX_BODY+1;break;}
            length=(size_t)amount;
        } else if(!g_ascii_strcasecmp(lines[i],"Content-Type")) {
            if(have_type){bad=true;break;}have_type=true;
            if(g_ascii_strncasecmp(value,"application/json",16) || (value[16] && value[16]!=';'))bad=true;
        }
    }
    g_strfreev(lines);g_free(headers);
    if(length>STUDIO_BASE_MAX_BODY){overlay_response(sock,413,"{\"error\":\"Native-base body limit\"}");return;}
    if(bad || !have_length || !have_type || !length || used-offset>length) {
        overlay_response(sock,400,"{\"error\":\"Expected bounded native-base JSON\"}");return;
    }
    char *body=g_malloc(length+1);size_t received=used-offset;
    memcpy(body,header+offset,received);const double deadline=now()+5;
    while(received<length) {
        const ssize_t amount=transfer(sock,body+received,length-received,false,deadline);
        if(amount<=0){g_free(body);return;}received+=(size_t)amount;
    }
    body[length]=0;StudioBaseRequest *request=NULL;char error[160]={0};
    int status=studio_base_prepare(body,length,&request,error,sizeof error);g_free(body);
    char *reply=NULL;
    if(status==200) {
        g_mutex_lock(&lock);const double at=now();studio_base_expire(at);
        status=studio_base_commit(request,at,capture_epoch,raw.bytes && at>=raw.at && at-raw.at<=2,error,sizeof error);
        if(status==200) {
            // Clear bytes and tags together. The renderer may now publish only
            // a result matching the accepted plan/revision and capture epoch.
            put(&display,NULL,0);
            StudioBaseSnapshot *active=studio_base_acquire(at,capture_epoch);
            if(active){base_timing_scope(active,capture_epoch);studio_base_release(active);}
            else {base_arrival_count=0;base_timing_seen=false;}
            render_requests++;g_cond_broadcast(&frame_changed);
            reply=base_state_locked(at);
        }
        g_mutex_unlock(&lock);
    }
    studio_base_request_free(request);
    if(!reply) {
        json_object *failure=json_object_new_object();
        json_object_object_add(failure,"error",json_object_new_string(error));
        reply=g_strdup(json_object_to_json_string_ext(failure,JSON_C_TO_STRING_PLAIN));json_object_put(failure);
    }
    overlay_response(sock,status,reply);g_free(reply);
}
/* Long-lived viewers have their own small budget. The listener has 32 workers;
 * at most eight can remain in a stream, preserving capacity for local controls.
 * Separate budgets prevent raw viewers from consuming composite viewer slots.
 */
static gint display_viewers, raw_viewers;
static bool acquire_viewer(gint *count) {
    for (;;) {
        gint current=g_atomic_int_get(count);
        if(current>=8)return false;
        if(g_atomic_int_compare_and_exchange(count,current,current+1))return true;
    }
}
static bool stream_peer_finished(GSocket *sock) {
    if(g_socket_is_closed(sock))return true;
    const GIOCondition ready=g_socket_condition_check(sock,G_IO_IN|G_IO_HUP|G_IO_ERR|G_IO_NVAL);
    if(ready&(G_IO_HUP|G_IO_ERR|G_IO_NVAL))return true;
    if(!(ready&G_IO_IN))return false;
    /* Linux commonly reports a normal TCP FIN as readable EOF, without HUP.
     * This read is explicitly nonblocking and consumes at most one byte.
     * Streaming responses accept no additional client request bytes either. */
    char byte;GError *error=NULL;
    const gssize amount=g_socket_receive_with_blocking(sock,&byte,1,FALSE,NULL,&error);
    const bool finished=amount>=0 || !g_error_matches(error,G_IO_ERROR,G_IO_ERROR_WOULD_BLOCK);
    g_clear_error(&error);return finished;
}
static void stream_http_frames_format(GSocket *sock,const Sample *store,bool raw_output,bool profile_output,bool rgb_output) {
    if(stream_peer_finished(sock))return;
    if(raw_output) {
        Sample first=latest(store);
        bool fresh=first.bytes && now()-first.at<=2;
        release(&first);
        if(!fresh) {
            char unavailable[]="HTTP/1.0 503 Service Unavailable\r\nRetry-After: 1\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            exact(sock,unavailable,sizeof unavailable-1,true,now()+5);
            return;
        }
    }
    const char *intro=rgb_output?
        "HTTP/1.0 200 OK\r\nCache-Control: no-store\r\nX-Overlay-Profiles: 1\r\nX-Overlay-Profile-Formats: jpeg,rgb8-v1\r\nX-Overlay-Frame-Format: rgb8-v1\r\nContent-Type: multipart/x-mixed-replace; boundary=frame\r\n\r\n":profile_output?
        "HTTP/1.0 200 OK\r\nCache-Control: no-store\r\nX-Overlay-Image-Codecs: png,jpeg\r\nX-Overlay-Profiles: 1\r\nX-Overlay-Profile-Formats: jpeg,rgb8-v1\r\nContent-Type: multipart/x-mixed-replace; boundary=frame\r\n\r\n":
        "HTTP/1.0 200 OK\r\nCache-Control: no-store\r\nX-Overlay-Image-Codecs: png,jpeg\r\nContent-Type: multipart/x-mixed-replace; boundary=frame\r\n\r\n";
    if(!exact(sock,(void*)intro,strlen(intro),true,now()+5))return;
    double previous=0,missing_since=now();
    for(;;) {
        const double started=now();
        if(stream_peer_finished(sock))return;
        Sample f=next_sample(store,previous);bool ok=true;
        if(raw_output && !f.bytes && (profile_output || store==&analytics)) {
            // Partial grid changes invalidate old annotations. At low frame
            // rates the next render may be later than next_sample's 100ms wait.
            // Keep connected readers waiting without replaying expired JPEGs.
            g_mutex_lock(&lock);
            const bool pending=raw.bytes && now()<grid_refresh_until;
            g_mutex_unlock(&lock);
            if(pending)continue;
        }
        if(raw_output && (!f.bytes || now()-f.at>2)) {release(&f);return;}
        if(f.bytes && f.at==previous) {release(&f);continue;}
        if(f.bytes) {
            missing_since=0;
            gsize n;const void *data=g_bytes_get_data(f.bytes,&n);char h[256];
            if(rgb_output && n!=VIDEO_PROFILE_RGB_BYTES){release(&f);return;}
            int hn=rgb_output?
                snprintf(h,sizeof h,"--frame\r\nContent-Type: application/x-overlay-rgb8\r\nContent-Length: %zu\r\nX-Width: %d\r\nX-Height: %d\r\nX-Stride: %d\r\n\r\n",n,
                    VIDEO_PROFILE_RGB_WIDTH,VIDEO_PROFILE_RGB_HEIGHT,VIDEO_PROFILE_RGB_STRIDE):
                snprintf(h,sizeof h,"--frame\r\nContent-Type: image/jpeg\r\nContent-Length: %zu\r\n\r\n",n);
            if(hn<0 || (size_t)hn>=sizeof h){release(&f);return;}
            double end=now()+5;
            ok=exact(sock,h,hn,true,end) && exact(sock,(void*)data,n,true,end) && exact(sock,"\r\n",2,true,end);
            previous=f.at;
        } else {
            if(!missing_since)missing_since=now();
            /* With no frame there is no write to discover a disconnected peer.
             * Bound this wait even when a TCP half-close is not reported as HUP.
             */
            if(now()-missing_since>=10) {release(&f);return;}
        }
        release(&f);if(!ok)return;
        if(!raw_output && output_period>0)pace(started+output_period);
    }
}
static void stream_http_frames(GSocket *sock,const Sample *store,bool raw_output,bool profile_output) {
    stream_http_frames_format(sock,store,raw_output,profile_output,false);
}
static void stream_http(GSocket *sock,const Sample *store,bool raw_output,bool profile_output) {
    stream_http_frames(sock,store,raw_output,profile_output);
#ifdef G_OS_WIN32
    g_private_replace(&pacing_timer,NULL);
#endif
}
/* Exact, bounded profile request. Reads never rewrite detector settings. */
static bool profile_access(GSocketConnection *conn,const char *header) {
    GSocketAddress *remote=g_socket_connection_get_remote_address(conn,NULL);
    bool local=remote && G_IS_INET_SOCKET_ADDRESS(remote) &&
        g_inet_address_get_is_loopback(g_inet_socket_address_get_address(G_INET_SOCKET_ADDRESS(remote)));
    if(remote)g_object_unref(remote);
    if(!local)return false;
    char **lines=g_strsplit(header,"\r\n",-1);
    unsigned hosts=0;bool valid=false;
    char *numeric=g_strdup_printf("127.0.0.1:%ld",port_setting("overlay_port",8095));
    char *named=g_strdup_printf("localhost:%ld",port_setting("overlay_port",8095));
    for(size_t i=1;lines[i] && *lines[i];i++) {
        char *colon=strchr(lines[i],':');if(!colon)continue;
        *colon++=0;if(g_ascii_strcasecmp(lines[i],"Host"))continue;
        hosts++;const char *value=g_strstrip(colon);
        valid=!strcmp(value,numeric) || !strcmp(value,named);
    }
    g_free(numeric);g_free(named);g_strfreev(lines);
    return hosts==1 && valid;
}
static bool profile_http(GSocketConnection *conn,GSocket *sock,const char *header) {
    const char prefix[]="GET /analytics?";
    if(strncmp(header,prefix,sizeof prefix-1))return false;
    if(!profile_access(conn,header)) {
        overlay_response(sock,403,"{\"error\":\"Loopback analytics source only\"}");return true;
    }
    const char *query=header+sizeof prefix-1;
    const bool rgb=!strncmp(query+10,"&format=rgb8-v1 HTTP/",strlen("&format=rgb8-v1 HTTP/"));
    if(strncmp(query,"overlays=",9) || query[9]<'0' || query[9]>'7' ||
       (!rgb && strncmp(query+10," HTTP/",6))) {
        overlay_response(sock,400,"{\"error\":\"Expected overlays=0..7\"}");return true;
    }
    const unsigned profile=(unsigned)(query[9]-'0');
    Sample *store=rgb?&analytics_rgb_profiles[profile]:&analytics_profiles[profile];
    gint *viewers=rgb?&profile_rgb_viewers[profile]:&profile_viewers[profile];
    if(!acquire_viewer(&profile_stream_viewers)) {
        overlay_response(sock,503,"{\"error\":\"Viewer limit reached\"}");return true;
    }
    // The first subscriber must wait for its own fresh render, rather than a
    // retained previous-demand image. Duplicate subscribers share one sample.
    g_mutex_lock(&lock);
    if(!g_atomic_int_get(viewers))put(store,NULL,0);
    g_atomic_int_inc(viewers);
    render_requests++;g_cond_broadcast(&frame_changed);
    g_mutex_unlock(&lock);
    const double deadline=now()+1.5;
    while(now()<deadline && !stream_peer_finished(sock)) {
        Sample first=latest(store);
        bool fresh=first.bytes && now()-first.at<=2;release(&first);
        if(fresh)break;
        g_usleep(10000);
    }
    if(rgb)stream_http_frames_format(sock,store,true,true,true);
    else stream_http(sock,store,true,true);
#ifdef G_OS_WIN32
    if(rgb)g_private_replace(&pacing_timer,NULL);
#endif
    g_mutex_lock(&lock);
    if(g_atomic_int_dec_and_test(viewers))put(store,NULL,0);
    g_mutex_unlock(&lock);
    g_atomic_int_add(&profile_stream_viewers,-1);
    return true;
}

static gboolean http_client(GThreadedSocketService *service,GSocketConnection *conn,
                            GObject *source,gpointer selected) {
    (void)service;(void)source;
    const Sample *store=selected;
    const bool raw_output=store==&raw;
    bool analytics_output=false;
    GSocket *sock=g_socket_connection_get_socket(conn);
    g_socket_set_blocking(sock,FALSE);
    char header[8192]={0};size_t used=0;double until=now()+5;
    while(!strstr(header,"\r\n\r\n")) {
        if(used==sizeof header-1)return TRUE;
        ssize_t n=transfer(sock,header+used,sizeof header-1-used,false,until);
        if(n<=0)return TRUE;
        used+=n;header[used]=0;
    }
    if(!raw_output && !g_strcmp0(g_getenv("VIDEO_COMPOSER_STUDIO_BASE"),"1") &&
                      (!strncmp(header,"POST /studio-base HTTP/",strlen("POST /studio-base HTTP/")) ||
                       !strncmp(header,"GET /studio-base HTTP/",strlen("GET /studio-base HTTP/")))) {
        studio_base_http(conn,sock,header,used,!strncmp(header,"GET ",4));return TRUE;
    }
    if(!raw_output && (!strncmp(header,"POST /overlay ",14) || !strncmp(header,"GET /overlay ",13))) {
        overlay_http(conn,sock,header,used,!strncmp(header,"GET ",4));return TRUE;
    }
    if(!raw_output && (!strncmp(header,"POST /controls HTTP/",strlen("POST /controls HTTP/")) ||
                       !strncmp(header,"GET /controls HTTP/",strlen("GET /controls HTTP/")))) {
        controls_http(conn,sock,header,used,!strncmp(header,"GET ",4));return TRUE;
    }
    if(strncmp(header,"GET ",4))return TRUE;
    if(!raw_output && profile_http(conn,sock,header))return TRUE;
    /* Keep status on the composite listener; other GETs stream only selected frames. */
    if(!raw_output && !strncmp(header,"GET /people-status ",19)) {
        const double scale = person_distance_scale();
        g_mutex_lock(&lock);double age=people_at?now()-people_at:0;unsigned count=people_at && age<2.5?nboxes:0;
        unsigned quadrant_count[4]={0,0,0,0};
        for(unsigned i=0;i<count;i++) {
            double center_x=(boxes[i][0]+boxes[i][2])*.5;
            double center_y=(boxes[i][1]+boxes[i][3])*.5;
            int quadrant=(center_y>=.5?2:0)+(center_x>=.5?1:0);
            quadrant_count[quadrant]++;
        }
        PersonDistances distances;
        person_distance_estimate(boxes, count, 1920, 1080, scale, &distances);
        uint64_t updates=people_updates,shown=rendered_update,scenes=scene_updates;
        uint64_t calls=native_render_calls,repeats=native_same_raw_calls;
        VideoProfileJpegStats profile_stats=native_profile_stats;
        unsigned active_profiles=native_profile_mask;
        unsigned active_rgb_profiles=native_rgb_profile_mask;
        uint64_t rgb_frames=native_rgb_profile_frames,rgb_bytes=native_rgb_profile_bytes;
        double delay=people_ms,shown_delay=people_render_ms,video_delay=frame_render_ms,scene_delay=scene_ms;
        double scene_cpu=scene_cpu_ms;
        unsigned mask=scene_mask;
        const double oldest_ms=grid_oldest_ms;
        bool sampled=people_at>0;g_mutex_unlock(&lock);
        char agebuf[32]="null",distance[32]="null",q_distance[4][32],body[1536],reply[2048];
        char grid_age[32]="null";
        if(oldest_ms>0)g_ascii_formatd(grid_age,sizeof grid_age,"%.1f",oldest_ms);
        if(sampled)g_ascii_formatd(agebuf,sizeof agebuf,"%.3f",age);
        if(isfinite(distances.closest_m))g_ascii_formatd(distance,sizeof distance,"%.2f",distances.closest_m);
        for(int q=0;q<4;q++) {
            g_strlcpy(q_distance[q],"null",sizeof q_distance[q]);
            if(isfinite(distances.quadrant_m[q]))g_ascii_formatd(q_distance[q],sizeof q_distance[q],"%.2f",distances.quadrant_m[q]);
        }
        int b=snprintf(body,sizeof body,"{\"updates\":%" G_GUINT64_FORMAT ",\"boxes\":%u,\"quadrants\":[%u,%u,%u,%u],\"sample_age_s\":%s,"
            "\"distance_m\":%s,\"quadrant_distance_m\":[%s,%s,%s,%s],"
            "\"people_ms\":%.1f,\"rendered_update\":%" G_GUINT64_FORMAT ",\"people_render_ms\":%.1f,"
            "\"frame_render_ms\":%.1f,\"grid_oldest_ms\":%s,\"scene_updates\":%" G_GUINT64_FORMAT ",\"scene_mask\":%u,\"scene_ms\":%.1f,\"scene_cpu_ms\":%.1f,"
            "\"render_calls\":%" G_GUINT64_FORMAT ",\"same_raw_render_calls\":%" G_GUINT64_FORMAT ",\"profile_mask\":%u,"
            "\"rgb_profile_mask\":%u,\"rgb_profile_frames\":%" G_GUINT64_FORMAT ",\"rgb_profile_bytes\":%" G_GUINT64_FORMAT ","
            "\"profile_jpeg_cache\":{\"hits\":%" G_GUINT64_FORMAT ",\"misses\":%" G_GUINT64_FORMAT ","
            "\"encodes\":%" G_GUINT64_FORMAT ",\"retained_bytes\":%" G_GUINT64_FORMAT "}}",
            updates,count,quadrant_count[0],quadrant_count[1],quadrant_count[2],quadrant_count[3],
            agebuf,distance,q_distance[0],q_distance[1],q_distance[2],q_distance[3],
            delay,shown,shown_delay,video_delay,grid_age,scenes,mask,scene_delay,scene_cpu,
            calls,repeats,active_profiles,active_rgb_profiles,rgb_frames,rgb_bytes,
            profile_stats.hits,profile_stats.misses,profile_stats.encodes,profile_stats.retained_bytes);
        if(b<0 || (size_t)b>=sizeof body) {
            overlay_response(sock,500,"{\"error\":\"Status unavailable\"}");return TRUE;
        }
        int n=snprintf(reply,sizeof reply,"HTTP/1.0 200 OK\r\nContent-Type: application/json\r\nX-Overlay-Image-Codecs: png,jpeg\r\nContent-Length: %d\r\n\r\n%s",b,body);
        if(n<0 || (size_t)n>=sizeof reply) {
            overlay_response(sock,500,"{\"error\":\"Status unavailable\"}");return TRUE;
        }
        exact(sock,reply,(size_t)n,true,now()+5);return TRUE;
    }
    if(!raw_output && !strncmp(header,"GET /analytics HTTP/",strlen("GET /analytics HTTP/"))) {
        GSocketAddress *remote=g_socket_connection_get_remote_address(conn,NULL);
        bool local=remote && G_IS_INET_SOCKET_ADDRESS(remote) &&
            g_inet_address_get_is_loopback(g_inet_socket_address_get_address(G_INET_SOCKET_ADDRESS(remote)));
        if(remote)g_object_unref(remote);
        if(!local || !control_host_valid(header)) {
            overlay_response(sock,403,"{\"error\":\"Loopback analytics source only\"}");return TRUE;
        }
        store=&analytics;analytics_output=true;
    }
    if(!analytics_output && strncmp(header,"GET / ",6) && strncmp(header,"GET /stream ",12)) {
        overlay_response(sock,404,"{\"error\":\"Not found\"}");return TRUE;
    }
    gint *viewers=raw_output?&raw_viewers:&display_viewers;
    if(!acquire_viewer(viewers)) {
        overlay_response(sock,503,"{\"error\":\"Viewer limit reached\"}");return TRUE;
    }
    if(analytics_output) {
        g_atomic_int_inc(&analytics_viewers);
        request_render();
        // Demand is registered before the first-frame wait, so a new reader
        // can trigger one clean render without an always-on extra encoder.
        const double deadline=now()+1.5;
        while(now()<deadline && !stream_peer_finished(sock)) {
            Sample first=latest(store);bool fresh=first.bytes && now()-first.at<=2;
            release(&first);if(fresh)break;
        g_usleep(10000);
        }
    }
    stream_http(sock,store,raw_output||analytics_output,false);
    if(analytics_output)g_atomic_int_add(&analytics_viewers,-1);
    g_atomic_int_add(viewers,-1);
    return TRUE;
}
static void listen_http(Sample *store,const char *bind_key,const char *port_key,
                        long default_port,const char *label) {
    GSocketService *server=g_threaded_socket_service_new(32);
    char *bind_address=string_setting(bind_key,"0.0.0.0");
    GInetAddress *ip=g_inet_address_new_from_string(bind_address);
    g_free(bind_address);
    if(!ip || g_inet_address_get_family(ip)!=G_SOCKET_FAMILY_IPV4)
        g_error("%s bind address must be IPv4",label);
    GSocketAddress *address=g_inet_socket_address_new(ip,(guint16)port_setting(port_key,default_port));
    g_object_unref(ip);
    GError *error=NULL;
    if(!g_socket_listener_add_address(G_SOCKET_LISTENER(server),address,G_SOCKET_TYPE_STREAM,G_SOCKET_PROTOCOL_TCP,NULL,NULL,&error))
        g_error("%s listen failed: %s",label,error->message);
    g_object_unref(address);
    g_signal_connect(server,"run",G_CALLBACK(http_client),store);
}
int main(void) {
    char *uuid=g_uuid_string_random();char instance[33];size_t instance_length=0;
    for(const char *p=uuid;*p && instance_length<32;p++)if(*p!='-')instance[instance_length++]=*p;
    instance[instance_length]=0;g_free(uuid);studio_base_initialize(instance);
#ifdef G_OS_WIN32
    const bool windows=true;
#else
    const bool windows=false;
#endif
    video_frame_intervals(getenv("VIDEO_COMPOSER_TARGET_FPS"),windows,&render_period,&output_period);
    const bool serve_raw=!g_strcmp0(getenv("VIDEO_COMPOSER_SERVE_RAW"),"1");
    const int grid=video_grid_configure(port_setting("overlay_port",8095),serve_raw?port_setting("raw_port",8090):0);
    if(grid<0) {
        g_printerr("Set all four VIDEO_COMPOSER_Q1_URL through Q4_URL to separate HTTP MJPEG inputs or omit all four.\n");
        return 2;
    }
    char *mqtt_enabled=string_setting("mqtt_enabled","on");
    gps_caption_start(!strcmp(mqtt_enabled,"on"));
    g_free(mqtt_enabled);
    listen_http(&display,"overlay_bind_address","overlay_port",8095,"Overlay");
    if(serve_raw) {
        const char *host=getenv("VIDEO_COMPOSER_RAW_HOST");
        const char *port=getenv("VIDEO_COMPOSER_RAW_PORT");
        long upstream_port=port && *port?strtol(port,NULL,10):8090;
        if(!grid && (!host || !*host || !strcmp(host,"127.0.0.1") || !strcmp(host,"localhost")) &&
           upstream_port==port_setting("raw_port",8090))
            g_error("Raw output requires a separate upstream endpoint");
        listen_http(&raw,"raw_bind_address","raw_port",8090,"Raw");
    }
    g_thread_unref(g_thread_new("capture",grid?capture_grid:capture,NULL));
    g_thread_unref(g_thread_new("people",detect,NULL));
    g_thread_unref(g_thread_new("scene",segment,NULL));
    g_thread_unref(g_thread_new("render",render,NULL));
    g_main_loop_run(g_main_loop_new(NULL,FALSE));
    return 0;
}
