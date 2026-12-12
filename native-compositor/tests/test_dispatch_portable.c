#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
/* Actual dispatch/pacing with owned GLib loopback sockets on Windows and Linux. */
#include <gio/gio.h>
static GSocket *readable_eof_socket;
static GIOCondition fixture_conditions(GSocket *socket,GIOCondition requested) {
    if(socket==readable_eof_socket && g_socket_is_closed(socket))return G_IO_NVAL;
    GIOCondition reported=g_socket_condition_check(socket,requested);
    if(socket==readable_eof_socket && (reported&G_IO_HUP)) {
        // Normalize Windows FD_CLOSE to Linux's readable-EOF-only readiness.
        // The underlying connection and its EOF read remain genuine TCP.
        reported&=~G_IO_HUP;
        if(requested&G_IO_IN)reported|=G_IO_IN;
    }
    return reported;
}
#define g_socket_condition_check fixture_conditions
#define main compositor_service_main
#include "core/video_composer.c"
#undef main
#include "dispatch_base_fixture.h"
#undef g_socket_condition_check

static gint render_calls;
void *video_renderer_new(void) { return (void*)1; }
void video_renderer_caption(void *p,const char *s) { (void)p;(void)s; }
void video_renderer_reset(void *p) { (void)p; }
void video_renderer_profile_jpeg_stats(void *p,VideoProfileJpegStats *out) {
    (void)p;if(out)*out=(VideoProfileJpegStats){0};
}
void gps_caption_text(char *text,size_t cap) { if(cap)text[0]=0; }
void gps_caption_start(bool enabled) { (void)enabled; }
int video_scene_views(const unsigned char *jpeg,size_t len,const unsigned char *direct,
                      int width,int height,unsigned char *out) {
    (void)jpeg;(void)len;(void)direct;(void)width;(void)height;(void)out;return -1;
}
int video_unavailable(unsigned char **out,size_t *len) {
    *out=malloc(4);memcpy(*out,"NONE",4);*len=4;return 0;
}
int video_render_profiles(void *p,const unsigned char *jpg,size_t len,
                          const unsigned char *classes,uint64_t gen,const double *found,
                          size_t count,unsigned char **out,size_t *outlen,
                          unsigned char **clean,size_t *cleanlen,unsigned requested,
                          unsigned char **variants,size_t *variant_lens) {
    (void)p;(void)classes;(void)gen;(void)found;(void)count;(void)requested;(void)variants;(void)variant_lens;
    *out=malloc(len);memcpy(*out,jpg,len);*outlen=len;
    if(clean){*clean=NULL;*cleanlen=0;}
    g_atomic_int_inc(&render_calls);return 0;
}
typedef struct { GSocketConnection *server,*client; } Pair;
int video_render_profiles_rgb(void *p,const unsigned char *jpg,size_t len,
                          const unsigned char *classes,uint64_t gen,const double *found,
                          size_t count,unsigned char **out,size_t *outlen,
                          unsigned char **clean,size_t *cleanlen,unsigned requested,
                          unsigned char **variants,size_t *variant_lens,
                          unsigned rgb_requested,unsigned char **rgb_variants,size_t *rgb_lens) {
    (void)rgb_requested;
    if(rgb_variants)for(unsigned i=0;i<8;i++){rgb_variants[i]=NULL;rgb_lens[i]=0;}
    return video_render_profiles(p,jpg,len,classes,gen,found,count,out,outlen,
        clean,cleanlen,requested,variants,variant_lens);
}
static Pair pair(void) {
    GSocketListener *listener=g_socket_listener_new();GError *error=NULL;
    GInetAddress *ip=g_inet_address_new_loopback(G_SOCKET_FAMILY_IPV4);
    GSocketAddress *address=g_inet_socket_address_new(ip,0),*effective=NULL;
    g_assert_true(g_socket_listener_add_address(listener,address,G_SOCKET_TYPE_STREAM,
        G_SOCKET_PROTOCOL_TCP,NULL,&effective,&error));g_assert_no_error(error);
    guint16 port=g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(effective));
    GSocketClient *dialer=g_socket_client_new();g_socket_client_set_enable_proxy(dialer,FALSE);
    Pair value={NULL,g_socket_client_connect_to_host(dialer,"127.0.0.1",port,NULL,&error)};
    g_assert_no_error(error);g_assert_nonnull(value.client);
    value.server=g_socket_listener_accept(listener,NULL,NULL,&error);g_assert_no_error(error);
    g_object_unref(effective);g_object_unref(address);g_object_unref(ip);
    g_object_unref(listener);g_object_unref(dialer);
    g_socket_set_blocking(g_socket_connection_get_socket(value.server),FALSE);
    g_socket_set_blocking(g_socket_connection_get_socket(value.client),FALSE);
    return value;
}
static gpointer viewer(gpointer data) {
    stream_http(g_socket_connection_get_socket(data),&display,false,false);return NULL;
}
static void update(Sample *sample,unsigned n) {
    char data[16];int len=snprintf(data,sizeof data,"JPEG-%06u",n);
    g_mutex_lock(&lock);put(sample,g_bytes_new(data,(gsize)len),now());g_mutex_unlock(&lock);
}
static gpointer producer(gpointer unused) {
    (void)unused;for(unsigned n=1;n<=40;n++){update(&display,n);g_usleep(10000);}return NULL;
}
static unsigned count_frames(GSocket *peer,double seconds) {
    GString *received=g_string_new(NULL);double until=now()+seconds;
    while(now()<until) {
        if(g_socket_condition_timed_wait(peer,G_IO_IN,10000,NULL,NULL)) {
            char bytes[4096];gssize n=g_socket_receive(peer,bytes,sizeof bytes,NULL,NULL);
            if(n>0)g_string_append_len(received,bytes,n);
        }
    }
    unsigned frames=0;const char *cursor=received->str;
    while((cursor=strstr(cursor,"--frame\r\n"))){frames++;cursor+=9;}
    g_string_free(received,TRUE);return frames;
}
static void finish(Pair *sockets,GThread *thread) {
    g_socket_close(g_socket_connection_get_socket(sockets->client),NULL);
    g_thread_join(thread);g_object_unref(sockets->client);g_object_unref(sockets->server);
}
static void source_dispatch(void) {
    Pair sockets=pair();update(&display,0);
    GThread *reader=g_thread_new("viewer",viewer,sockets.server);
    GThread *writer=g_thread_new("producer",producer,NULL);
    unsigned count=count_frames(g_socket_connection_get_socket(sockets.client),.55);
    g_thread_join(writer);finish(&sockets,reader);
    g_test_message("Delivered %u advancing frames",count);
    g_assert_cmpuint(count,>=,8);
    if(output_period>0)g_assert_cmpuint(count,<=,20);
}
static void no_duplicates(void) {
    Pair sockets=pair();update(&display,100);
    GThread *reader=g_thread_new("viewer",viewer,sockets.server);
    unsigned count=count_frames(g_socket_connection_get_socket(sockets.client),.3);
    finish(&sockets,reader);g_assert_cmpuint(count,==,1);
}
typedef struct {GSocketConnection *connection;gint finished;} IdleViewer;
static gpointer idle_viewer(gpointer data) {
    IdleViewer *viewer=data;g_assert_true(acquire_viewer(&display_viewers));
    stream_http(g_socket_connection_get_socket(viewer->connection),&display,false,false);
    g_atomic_int_add(&display_viewers,-1);g_atomic_int_set(&viewer->finished,1);return NULL;
}
static void normal_fin_releases_idle_viewer(void) {
    Pair sockets=pair();update(&display,200);IdleViewer viewer={sockets.server,0};
    readable_eof_socket=g_socket_connection_get_socket(sockets.server);
    GThread *thread=g_thread_new("idle-viewer",idle_viewer,&viewer);
    g_assert_cmpuint(count_frames(g_socket_connection_get_socket(sockets.client),.1),==,1);
    // A normal TCP FIN can be readable EOF without HUP on the receiving socket.
    // Retain the client's read side so reset/HUP cannot hide this lifecycle case.
    g_assert_true(g_socket_shutdown(g_socket_connection_get_socket(sockets.client),FALSE,TRUE,NULL));
    double deadline=now()+.75;
    while(!g_atomic_int_get(&viewer.finished) && now()<deadline)g_usleep(1000);
    bool released=g_atomic_int_get(&viewer.finished)!=0;
    if(!released)g_socket_close(g_socket_connection_get_socket(sockets.server),NULL);
    g_thread_join(thread);g_socket_close(g_socket_connection_get_socket(sockets.client),NULL);
    readable_eof_socket=NULL;
    g_object_unref(sockets.client);g_object_unref(sockets.server);
    g_assert_true(released);g_assert_cmpint(g_atomic_int_get(&display_viewers),==,0);
}
static void raw_and_overlay_dispatch(void) {
    update(&raw,0);g_atomic_int_set(&render_calls,0);
    g_thread_unref(g_thread_new("renderer",render,NULL));
    double started=now();
    for(unsigned n=1;n<=30;n++){update(&raw,n);g_usleep(10000);}
    double elapsed=now()-started;
    unsigned count=(unsigned)g_atomic_int_get(&render_calls);
    g_assert_cmpuint(count,>=,7);
    if(render_period>0)g_assert_cmpuint(count,<=,(unsigned)ceil(elapsed/render_period)+2);
    g_usleep(100000);unsigned previous=(unsigned)g_atomic_int_get(&render_calls);
    g_usleep(100000);g_assert_cmpuint((unsigned)g_atomic_int_get(&render_calls),<=,previous+1);
    request_render();double deadline=now()+.4;
    while(now()<deadline && (unsigned)g_atomic_int_get(&render_calls)==previous)g_usleep(1000);
    g_assert_cmpuint((unsigned)g_atomic_int_get(&render_calls),>,previous);
}
static void bounded_pacing(void) {
    double start=now();pace(INFINITY);pace(NAN);pace(start-1);
    g_assert_cmpfloat(now()-start,<,.1);
    start=now();pace(start+.02);double elapsed=now()-start;
    g_assert_cmpfloat(elapsed,>=,.015);g_assert_cmpfloat(elapsed,<,.3);
}
#ifndef PORTABLE_DISPATCH_FIXTURE_MAIN
#define PORTABLE_DISPATCH_FIXTURE_MAIN main
#endif
int PORTABLE_DISPATCH_FIXTURE_MAIN(int argc,char **argv) {
    g_test_init(&argc,&argv,NULL);
#ifdef G_OS_WIN32
    const bool windows=true;
#else
    const bool windows=false;
#endif
    video_frame_intervals(NULL,windows,&render_period,&output_period);
    g_test_add_func("/portable/source-dispatch",source_dispatch);
    g_test_add_func("/portable/no-duplicate-display",no_duplicates);
    g_test_add_func("/portable/normal-fin-releases-idle-viewer",normal_fin_releases_idle_viewer);
    g_test_add_func("/portable/raw-and-overlay-dispatch",raw_and_overlay_dispatch);
    g_test_add_func("/portable/bounded-owned-pacing",bounded_pacing);
    return g_test_run();
}
