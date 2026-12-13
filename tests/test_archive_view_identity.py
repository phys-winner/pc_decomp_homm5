"""Archive slab identity is stable across handles, invalidated by file metadata."""
import unittest
from test_static_tls import ROOT,compile_probe

class ArchiveViewIdentityTest(unittest.TestCase):
 def test_stat_identity(self):
  source=(ROOT/'android/host/files.c').read_text()
  start=source.index('/* Mapping handles are short lived')
  code=source[start:source.index('static uint64_t map_log_views',start)]
  fixture=r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
typedef uint64_t dev_t,ino_t;
typedef int64_t off_t;
struct stat { dev_t st_dev;ino_t st_ino;off_t st_size;struct timespec st_mtim,st_ctim; };
/* SOURCE */
int main(void){
 struct stat st={1,2,123,{4,5},{6,7}};uint64_t original=archive_view_key(&st);
 assert(original&&archive_view_key(&st)==original);
 ++st.st_dev;assert(archive_view_key(&st)!=original);--st.st_dev;
 ++st.st_ino;assert(archive_view_key(&st)!=original);--st.st_ino;
 ++st.st_size;assert(archive_view_key(&st)!=original);--st.st_size;
 ++st.st_mtim.tv_sec;assert(archive_view_key(&st)!=original);--st.st_mtim.tv_sec;
 ++st.st_mtim.tv_nsec;assert(archive_view_key(&st)!=original);--st.st_mtim.tv_nsec;
 ++st.st_ctim.tv_sec;assert(archive_view_key(&st)!=original);--st.st_ctim.tv_sec;
 ++st.st_ctim.tv_nsec;assert(archive_view_key(&st)!=original);--st.st_ctim.tv_nsec;
 assert(archive_view_key(&st)==original);
 for(unsigned i=0;i<100;++i){st.st_ino=100+i;uint64_t next=archive_view_key(&st);assert(next>original);original=next;}
 st.st_ino=2;assert(archive_view_key(&st)>original);
 puts("PASS archive identity: handle-independent dev/inode/size/mtime/ctime key, nanosecond mutations and bounded eviction never recycle identity");
}
'''.replace('/* SOURCE */',code)
  compile_probe('archive-view-identity',fixture,{})

if __name__=='__main__':unittest.main()
