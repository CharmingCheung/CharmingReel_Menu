/* Original bytes only. Tests file cursors, EOF and namespace isolation. */
#include "android_host_probe.c"
#include <assert.h>
int main(void) {
    char file[]="/data/local/tmp/charming-fd-XXXXXX";
    int fd=mkstemp(file);assert(fd>=0);
    uint8_t data[8192];for(unsigned i=0;i<sizeof(data);i++)data[i]=i%251;
    assert(write(fd,data,sizeof(data))==(ssize_t)sizeof(data));
    struct directory_entry entry={.path="VIDEO_TS/VTS_01_1.VOB",.fd=fd,.size=sizeof(data)};
    struct directory_source source={.root="/private-disc",.count=1,.files=&entry};
    assert(!directory_open_file(&source,"../secret"));assert(!directory_open_file(&source,"/absolute"));
    BD_FILE_H *a=directory_open_file(&source,"video_ts/vts_01_1.vob"),*b=directory_open_file(&source,entry.path);assert(a&&b);
    uint8_t result[64];assert(a->read(a,result,32)==32&&!memcmp(result,data,32));
    assert(b->read(b,result,64)==64&&!memcmp(result,data,64));assert(a->tell(a)==32);
    assert(a->seek(a,4093,SEEK_SET)==4093);assert(a->read(a,result,64)==64&&!memcmp(result,data+4093,64));assert(b->tell(b)==64);
    assert(b->seek(b,8192,SEEK_SET)==8192&&b->read(b,result,1)==0);assert(a->seek(a,-9000,SEEK_CUR)==-1);
    assert(a->write(a,result,1)==-1);a->close(a);b->close(b);
    directory_active=&source;int opened=directory_dvd_open("/private-disc/VIDEO_TS//VTS_01_1.VOB");assert(opened>=0);close(opened);
    assert(directory_dvd_open("/private-disc/../secret")==-1);assert(directory_dvd_open("/other/file")==-2);
    directory_active=NULL;close(fd);unlink(file);return 0;
}
