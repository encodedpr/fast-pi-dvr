#define _GNU_SOURCE
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#define main compositor_service_main
#include "core/video_composer.c"
#undef main
#include "dispatch_base_fixture.h"

static gint render_calls;
void *video_renderer_new(void) { return (void*)1; }
void video_renderer_caption(void *p,const char *s) { (void)p;(void)s; }
void video_renderer_reset(void *p) { (void)p; }
void video_renderer_profile_jpeg_stats(void *p,VideoProfileJpegStats *out) {
    (void)p;if(out)*out=(VideoProfileJpegStats){0};
}
void gps_caption_text(char *text,size_t cap) { if(cap)text[0]=0; }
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

typedef struct {GSocket *socket;Sample *sample;} Stream;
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
static gpointer stream_fixture(gpointer data) {
    Stream *context=data;stream_http(context->socket,context->sample,false,false);return NULL;
}
static void update(Sample *sample,unsigned n) {
    char data[16];int len=snprintf(data,sizeof data,"JPEG-%06u",n);
    g_mutex_lock(&lock);put(sample,g_bytes_new(data,(gsize)len),now());g_mutex_unlock(&lock);
}
static gpointer publish_display(gpointer data) {
    (void)data;for(unsigned n=1;n<=40;n++){update(&display,n);g_usleep(10000);}return NULL;
}
static unsigned count_frames(int peer,double seconds) {
    GString *received=g_string_new(NULL);double until=now()+seconds;
    while(now()<until) {
        struct pollfd fd={peer,POLLIN,0};
        if(poll(&fd,1,10)>0) {
            char bytes[4096];ssize_t n=recv(peer,bytes,sizeof bytes,MSG_DONTWAIT);
            if(n>0)g_string_append_len(received,bytes,n);
        }
    }
    unsigned frames=0;const char *cursor=received->str;
    while((cursor=strstr(cursor,"--frame\r\n"))){frames++;cursor+=9;}
    g_string_free(received,TRUE);return frames;
}
static void stream_rate(void) {
    int pair[2];g_assert_cmpint(socketpair(AF_UNIX,SOCK_STREAM,0,pair),==,0);
    GSocket *socket=g_socket_new_from_fd(pair[0],NULL);g_socket_set_blocking(socket,FALSE);
    Stream context={socket,&display};update(&display,0);
    GThread *viewer=g_thread_new("viewer",stream_fixture,&context);
    GThread *producer=g_thread_new("producer",publish_display,NULL);
    unsigned count=count_frames(pair[1],.55);g_thread_join(producer);
    shutdown(pair[1],SHUT_RDWR);close(pair[1]);g_thread_join(viewer);g_object_unref(socket);
    g_test_message("Received %u advancing frames in0.55seconds",count);
    g_assert_cmpuint(count,>=,12);
}
static void no_duplicate_display(void) {
    int pair[2];g_assert_cmpint(socketpair(AF_UNIX,SOCK_STREAM,0,pair),==,0);
    GSocket *socket=g_socket_new_from_fd(pair[0],NULL);g_socket_set_blocking(socket,FALSE);
    Stream context={socket,&display};update(&display,100);
    GThread *viewer=g_thread_new("viewer",stream_fixture,&context);
    unsigned count=count_frames(pair[1],.45);
    shutdown(pair[1],SHUT_RDWR);close(pair[1]);g_thread_join(viewer);g_object_unref(socket);
    g_assert_cmpuint(count,==,1);
}
static void render_on_delivery(void) {
    update(&raw,0);g_atomic_int_set(&render_calls,0);
    g_thread_unref(g_thread_new("render-fixture",render,NULL));
    for(unsigned n=1;n<=30;n++){update(&raw,n);g_usleep(10000);}
    unsigned count=(unsigned)g_atomic_int_get(&render_calls);
    g_test_message("Rendered %u deliveries in0.30seconds",count);
    g_assert_cmpuint(count,>=,12);
    unsigned previous=count;g_usleep(100000);
    g_assert_cmpuint((unsigned)g_atomic_int_get(&render_calls),<=,previous+1);
}
int main(int argc,char **argv) {
    g_test_init(&argc,&argv,NULL);
    g_test_add_func("/dispatch/stream-source-rate",stream_rate);
    g_test_add_func("/dispatch/no-duplicate-display",no_duplicate_display);
    g_test_add_func("/dispatch/render-on-delivery",render_on_delivery);
    return g_test_run();
}
