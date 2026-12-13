"""Exercise listing index collisions/order/invalidation and MapView log batches."""
import re
import unittest
from test_files_ansi import HARNESS
from test_static_tls import ROOT, compile_probe
from test_d3d_lifecycle import function

INDEX_MAIN = r'''
int main(void) {
    const char *extensions[]={"PAK","ZIP","H5U","H5M","H5C","H5P"};
    for(unsigned i=0;i<6;++i){char path[80];sprintf(path,"C:/game/test.%s",extensions[i]);assert(archive_path(path));
        sprintf(path,"C:/profiles/test.%s",extensions[i]);assert(!archive_path(path));}
    assert(!archive_path("C:/game/mod.h5u.tmp")&&!archive_path("C:/game2/mod.h5u"));
    assert(!archive_cache_disabled);archive_changed("C:/game/MOD.H5U");assert(archive_cache_disabled);
    archive_cache_disabled=0;archive_changed("C:/profiles/test.h5u");assert(!archive_cache_disabled);
    char names[4][64];unsigned found=0;
    uint32_t bucket=folded_hash("first.xdb")&31;
    strcpy(names[found++],"first.xdb");
    for(unsigned i=0;found<3;++i){char candidate[64];sprintf(candidate,"file_%u.xdb",i);
        if((folded_hash(candidate)&31)==bucket)strcpy(names[found++],candidate);}
    strcpy(names[3],"FIRST.XDB");
    for(unsigned i=0;i<4;++i)directories[0].names[i]=names[i];
    directories[0].names[4]=NULL;
    void_blocking_begin();
    dir_listing *l=listing_get(game_root,1);assert(l&&l->count==4&&l->name_bucket_count==32);
    for(int i=0;i<4;++i)assert(!strcmp(l->entries[i].name,names[i]));
    assert(listing_find(l,"FIRST.XDB")==&l->entries[0]);
    for(int i=1;i<3;++i)assert(listing_find(l,names[i])==&l->entries[i]);
    for(unsigned i=0;i<1000;++i)assert(!listing_find(l,"absent.xdb"));
    assert(opens[0]==1);
    /* Allocation fallback has exactly the same lookup result/order. */
    l->name_bucket_count=0;assert(listing_find(l,"FIRST.XDB")==&l->entries[0]);
    assert(!listing_find(l,"absent.xdb"));l->name_bucket_count=32;
    /* Create, remove and rename invalidate both positive and negative entries. */
    directories[0].names[4]="created.xdb";directories[0].names[5]=NULL;
    listing_forget_parent("C:/game/created.xdb",0);l=listing_get(game_root,1);
    assert(listing_find(l,"CREATED.XDB")&&opens[0]==2);
    directories[0].names[4]="renamed.xdb";
    listing_forget_parent("C:/game/created.xdb",0);listing_forget_parent("C:/game/renamed.xdb",0);
    l=listing_get(game_root,1);assert(!listing_find(l,"created.xdb")&&listing_find(l,"renamed.xdb"));
    directories[0].names[4]=NULL;listing_forget_parent("C:/game/renamed.xdb",0);
    l=listing_get(game_root,1);assert(!listing_find(l,"renamed.xdb"));
    listing_forget(game_root);void_blocking_end();
    assert(!listing_lock&&!released);
    puts("PASS listing hash collisions, original order/case precedence, allocation fallback, warm misses, create/delete/rename invalidation");
    return 0;
}
'''

LOG_PROBE = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
static int void_verbose, released;
static unsigned logs, sections;
static uint64_t map_log_views, map_log_bytes, last_views, last_bytes;
static void void_blocking_begin(void){assert(!released);released=1;++sections;}
static void void_blocking_end(void){assert(released);released=0;}
static void void_log(const char *format,...){
 assert(released&&format);++logs;va_list ap;va_start(ap,format);
 (void)va_arg(ap,unsigned);(void)va_arg(ap,unsigned long long);(void)va_arg(ap,unsigned long long);
 (void)va_arg(ap,unsigned);last_views=va_arg(ap,unsigned long long);last_bytes=va_arg(ap,unsigned long long);va_end(ap);
}
/* ACTUAL */
int main(void){
 map_log_view(1,0,123,1);assert(!logs&&!map_log_views&&!map_log_bytes);
 void_verbose=1;
 for(unsigned i=0;i<28323;++i)map_log_view(1,i*64,64,1);
 assert(logs==114&&sections==logs&&!released);
 assert(last_views==28160&&last_bytes==28160ull*64);
 map_log_view(1,1,7,0);assert(logs==115&&last_views==28324&&last_bytes==28323ull*64+7);
 puts("PASS verbose MapView batching: 28323 successes -> 114 lines, cumulative totals, every failure, no quiet overhead");
 return 0;
}
'''


class FilesIndexTest(unittest.TestCase):
    def test_hash_index(self):
        source = (ROOT / "android/host/files.c").read_text(encoding="utf-8")
        listings = source[source.index("/* ---------------------------------------------------- directory listings */"):source.index("void void_files_set_overlay(")]
        prefix = HARNESS[:HARNESS.index('#include "listings.h"')]
        strings = (ROOT / "android/host/strings.c").read_text(encoding="utf-8").replace('#include "host.h"', '')
        host = (ROOT / "android/host/host.h").read_text(encoding="utf-8")
        perf = re.search(r"enum \{\s*VOID_PERF_FILE_OPEN\b.*?\};", host, re.S).group()
        compile_probe("files-index", prefix.replace("/* ACTUAL_PERF_KINDS */", perf) + listings + INDEX_MAIN,
                      {"strings.h": strings}, ["/wd4505"])

    def test_archive_log_batching(self):
        source = (ROOT / "android/host/files.c").read_text(encoding="utf-8")
        compile_probe("files-map-log", LOG_PROBE.replace("/* ACTUAL */", function(source, "static void map_log_view(")), {})


if __name__ == "__main__":
    unittest.main()
