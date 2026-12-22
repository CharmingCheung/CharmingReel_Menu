/* Original preopened-file bridge. Metadata/fds only; no JNI or network in callbacks. */
#include <libbluray/filesystem.h>
#include <dirent.h>
#include <sys/stat.h>
#include <strings.h>
struct directory_entry { char *path; int fd; int64_t size; };
struct directory_source { char *root; int count; struct directory_entry *files; };
static struct directory_source *directory_active;
static int directory_safe(const char *path, int empty) {
    if (!path || strlen(path)>1024 || (!*path && !empty) || *path=='/') return 0;
    const char *start=path;
    for (const char *p=path;;p++) {
        if (*p && ((unsigned char)*p<32 || *p=='\\' || *p==':')) return 0;
        if (!*p || *p=='/') {
            size_t n=(size_t)(p-start);
            if ((!n && *path) || n>255 || (n==1 && *start=='.') || (n==2 && start[0]=='.' && start[1]=='.')) return 0;
            if (!*p) return 1;
            start=p+1;
        }
    }
}
static struct directory_entry *directory_find(struct directory_source *s,const char *path) {
    if (!s || !directory_safe(path,0)) return NULL;
    for (int i=0;i<s->count;i++) if (!strcasecmp(s->files[i].path,path)) return &s->files[i];
    return NULL;
}
struct directory_handle { BD_FILE_H api; int fd; int64_t position,size; };
static void directory_file_close(BD_FILE_H *f) { struct directory_handle *h=f->internal; close(h->fd); free(h); }
static int64_t directory_file_seek(BD_FILE_H *f,int64_t offset,int32_t origin) {
    struct directory_handle *h=f->internal;
    int64_t base=origin==SEEK_SET?0:origin==SEEK_CUR?h->position:origin==SEEK_END?h->size:-1;
    if (base<0 || offset < -base || offset>INT64_MAX-base) return -1;
    h->position=base+offset; return h->position;
}
static int64_t directory_file_tell(BD_FILE_H *f) { return ((struct directory_handle *)f->internal)->position; }
static int directory_file_eof(BD_FILE_H *f) { struct directory_handle *h=f->internal;return h->position>=h->size; }
static int64_t directory_file_read(BD_FILE_H *f,uint8_t *buffer,int64_t count) {
    struct directory_handle *h=f->internal;
    if (count<0 || count>8*1024*1024) return -1;
    if (h->position>=h->size) return 0;
    if (count>h->size-h->position) count=h->size-h->position;
    int64_t done=0;
    while (done<count) {
        size_t take=count-done>32768?32768:(size_t)(count-done);
        ssize_t got=pread64(h->fd,buffer+done,take,h->position);
        if (got<0 && errno==EINTR) continue;
        if (got<=0) return -1;
        done+=got;h->position+=got;
    }
    return done;
}
static int64_t directory_file_write(BD_FILE_H *f,const uint8_t *p,int64_t n) { (void)f;(void)p;(void)n;return -1; }
static BD_FILE_H *directory_open_file(void *opaque,const char *path) {
    struct directory_entry *entry=directory_find(opaque,path);if (!entry) return NULL;
    struct directory_handle *h=calloc(1,sizeof(*h));if (!h) return NULL;
    h->fd=fcntl(entry->fd,F_DUPFD_CLOEXEC,0);if(h->fd<0){free(h);return NULL;}
#ifdef POSIX_FADV_RANDOM
    (void)posix_fadvise(h->fd,0,0,POSIX_FADV_RANDOM);
#endif
    h->size=entry->size;
    h->api=(BD_FILE_H){.internal=h,.close=directory_file_close,.seek=directory_file_seek,.tell=directory_file_tell,
        .eof=directory_file_eof,.read=directory_file_read,.write=directory_file_write};return &h->api;
}
struct directory_listing { BD_DIR_H api; DIR *dir; };
static void directory_dir_close(BD_DIR_H *d) {struct directory_listing *h=d->internal;closedir(h->dir);free(h);}
static int directory_dir_read(BD_DIR_H *d,BD_DIRENT *entry) {
    struct dirent *next=readdir(((struct directory_listing *)d->internal)->dir);if (!next) return 1;
    size_t n=strlen(next->d_name);if(n>=sizeof(entry->d_name))return -1;memcpy(entry->d_name,next->d_name,n+1);return 0;
}
static BD_DIR_H *directory_open_dir(void *opaque,const char *path) {
    struct directory_source *s=opaque;if(!directory_safe(path,1))return NULL;
    char full[PATH_MAX];if(snprintf(full,sizeof(full),"%s/%s",s->root,path)>=(int)sizeof(full))return NULL;
    struct directory_listing *h=calloc(1,sizeof(*h));if(!h)return NULL;
    h->dir=opendir(full);if(!h->dir){free(h);return NULL;}
    h->api=(BD_DIR_H){.internal=h,.close=directory_dir_close,.read=directory_dir_read};return &h->api;
}
static int directory_dvd_open(const char *path) {
    struct directory_source *s=directory_active;if(!s)return -2;
    size_t prefix=strlen(s->root);if(strncmp(path,s->root,prefix)||path[prefix]!='/')return -2;
    char relative[1025];size_t used=0;
    for(const char *p=path+prefix+1;*p;p++) {
        if(*p=='/' && (!used || relative[used-1]=='/'))continue;
        if(used>=sizeof(relative)-1)return -1;
        relative[used++]=*p;
    }
    relative[used]=0;
    struct directory_entry *entry=directory_find(s,relative);
    if(!entry)return -1;
    int fd=fcntl(entry->fd,F_DUPFD_CLOEXEC,0);
#ifdef POSIX_FADV_RANDOM
    if(fd>=0)(void)posix_fadvise(fd,0,0,POSIX_FADV_RANDOM);
#endif
    return fd;
}
static void directory_free(struct directory_source *s) {
    if(!s)return;if(s->files)for(int i=0;i<s->count;i++)free(s->files[i].path);free(s->files);free(s->root);free(s);
}
