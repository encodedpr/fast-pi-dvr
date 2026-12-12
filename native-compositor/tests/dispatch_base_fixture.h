#pragma once
/* These fixtures exercise the ordinary camera path. Fail if a Studio base
 * lease unexpectedly becomes active instead of silently rendering a fallback. */
int video_render_profiles_base(void *p,const unsigned char *jpg,size_t len,
                              const unsigned char *classes,uint64_t gen,const double *found,
                              size_t count,unsigned char **out,size_t *outlen,
                              unsigned char **clean,size_t *cleanlen,unsigned requested,
                              unsigned char **variants,size_t *variant_lens,
                              unsigned rgb_requested,unsigned char **rgb_variants,size_t *rgb_lens,
                              const StudioBaseSnapshot *base) {
    g_assert_null(base);
    return video_render_profiles_rgb(p,jpg,len,classes,gen,found,count,out,outlen,
        clean,cleanlen,requested,variants,variant_lens,rgb_requested,rgb_variants,rgb_lens);
}
