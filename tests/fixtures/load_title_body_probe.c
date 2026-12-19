/* Synthetic native CML/Layout ABI; XML metadata supplies the real descriptors.
   No renderer, font image, engine texture or host COM lookup is present. */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "load_rows.h"
static unsigned char memory[0x1200000], snapshot[0x1200000];
#define GPTR(a) (memory+(uint32_t)(a))
#define MEM32(a) (*(uint32_t*)GPTR(a))
#define MEM8(a) (*(uint8_t*)GPTR(a))
#define MEMF(a) (*(float*)GPTR(a))
static void fixture_log(const char *s,...){(void)s;}
#define VLOG(...) fixture_log(__VA_ARGS__)
typedef void (*void_fn)(void);
typedef struct {uint32_t gp[8],flags; double fp[8];} void_regs;
static void_regs machine, draw_input, draw_output;
#define g_ecx machine.gp[1]
#define g_esp machine.gp[4]
static void void_regs_save(void_regs *r){*r=machine;}
static void void_regs_load(const void_regs *r){machine=*r;}
/* TYPES */
static scale_layer layers[2];
static struct {uint32_t method;void_fn original;} layer_draw_hooks[2];
static struct {uint32_t screen;} viewport,fit;
static unsigned preparing_layer,drawing_layer,canvas_epoch=1,layer_frame,layer_draw_order;
static uint32_t safe_root,viewport_scratch,modal_widget;
/* Same record scale_load_title writes and scale_anchor reads through
   scale_load_column_extra (extracted with the production function). */
static struct { uint32_t window, placement, root; float extra; } load_column[64];
static unsigned load_column_count;
static float scale_load_column_extra(uint32_t child, uint32_t placement, uint32_t root);
static float safe_active[4];
static int scale_percent=200,missing,live=1,replace_placement,replace_vector;
static unsigned layouts,measures,draws,reanchors;
static uint32_t title_widget,paper_widget,body_widget,list_widget,action,erase,menu,cancel,extra,hit,hidden;
static const fixture_case *active_case;
static float expected_delta,expected_y[32],original_y[32],expected_top;
static int void_vm_readable(uint32_t a,uint32_t n){return a>=256&&(uint64_t)a+n<=sizeof memory;}
static int void_vm_writable(uint32_t a,uint32_t n){return void_vm_readable(a,n);}
static uint32_t scale_read32(uint32_t a){return void_vm_readable(a,4)?MEM32(a):0;}
static uint32_t scale_placement(uint32_t w){return scale_read32(w+0x140);}
static uint32_t void_galloc(uint32_t n){assert(n==16);return 0xA1000;}
static void dummy(void){}
static void_fn void_dispatch_find(uint32_t a){return !missing&&a?dummy:NULL;}
static void clobber(void){g_ecx=123;g_esp+=16;machine.flags^=123;machine.fp[2]=4.5;}
static float native_axis(uint32_t p,unsigned axis,const float rect[4]){
    float span=rect[axis+2]-rect[axis],size=MEMF(p+0xA4+axis*4),pos=MEMF(p+0x88+axis*4);
    unsigned mode=MEM32(p+(axis?0x94:0x9C));
    return rect[axis]+(mode==1?truncf((span-truncf(size))*.5f)+pos:
        mode==2?span-size+pos:mode==3?MEMF(p+0xB0+axis*4):pos);
}
static void fixture_layout(uint32_t w,const float rect[4]){
    uint32_t p=scale_placement(w);memcpy(GPTR(w+0xDC),rect,16);
    MEMF(w+0x64)=native_axis(p,0,rect);MEMF(w+0x68)=native_axis(p,1,rect);
    float child_rect[4]={MEMF(w+0x64),MEMF(w+0x68),MEMF(w+0x64)+MEMF(p+0xA4),MEMF(w+0x68)+MEMF(p+0xA8)};
    for(uint32_t at=MEM32(w+0xA4);at&&at<MEM32(w+0xA8);at+=4)fixture_layout(MEM32(at),child_rect);
}
static uint32_t void_call_guest_this(uint32_t method,uint32_t self,int n,const uint32_t *args){
    clobber();
    if(method==0x1234){assert(!n&&!args);++measures;return self+0xC;}
    assert(method==0x5678&&n==1&&args);++layouts;
    fixture_layout(self,(const float*)GPTR(*args));
    if(replace_placement){MEM32(self+0x140)=0;replace_placement=0;}
    if(replace_vector){MEM32(0x100A8)-=4;replace_vector=0;}
    return 0;
}
static int scale_layer_live(const scale_layer *l){return live&&l->screen!=0;}
static uint32_t scale_modal_widget(uint32_t root){(void)root;return modal_widget;}
static void scale_resource_text(uint32_t w,unsigned d,unsigned *r,int inside){(void)w;(void)d;(void)r;(void)inside;clobber();}
static void scale_scenario_title(uint32_t w){(void)w;assert(0);}
static void scale_cinematic_text(uint32_t w,unsigned d,unsigned *r){(void)w;(void)d;(void)r;assert(0);}
static void scale_touch_tooltip(uint32_t root,float w,float h){(void)root;(void)w;(void)h;clobber();}
static void ordinary_fit(void);
static int scale_relayout_layer(const scale_layer *l){(void)l;++reanchors;ordinary_fit();return live;}
static void scale_cutout_insets(uint32_t s,float w,float h,float out[4]){(void)s;(void)w;(void)h;memset(out,0,16);}
static void scale_anchor(uint32_t p,unsigned d,scale_pass *pass){(void)p;(void)d;(void)pass;ordinary_fit();}
static float scale_town_lanes(uint32_t r,float w,int a){(void)r;(void)w;(void)a;return 0;}
static void scale_load_title(uint32_t root,float width,float height);
static int scale_prepare_layer(const scale_layer *l);
/* ACTUAL */
static void near_at(float a,float b,int line){
    if(fabsf(a-b)>.05f)fprintf(stderr,"line %d: %.6f != %.6f\n",line,a,b);
    assert(fabsf(a-b)<=.05f);
}
#define near(a,b) near_at((a),(b),__LINE__)
static void make_window(uint32_t w,uint32_t p,const char *name,float x,float y,float width,float height){
    MEM32(w)=w+0x300;MEM32(w+0x304)=REFRESH;MEM32(w+0x324)=0x5678;MEM32(w+0x140)=p;
    MEM8(p+0x70)=1;MEMF(p+0x88)=x;MEMF(p+0x8C)=y;MEMF(p+0xA4)=width;MEMF(p+0xA8)=height;
    memcpy(GPTR(p+0x200),name,strlen(name));MEM32(p+0x58)=p+0x200;MEM32(p+0x5C)=p+0x200+(uint32_t)strlen(name);
    MEM32(w+0x28)=0x10000;MEMF(w+0x84)=.75f;MEMF(w+0x88)=.5f;
}
static void ordinary_fit(void){
    const float parent[4]={0,0,MEMF(VX),768};
    for(uint32_t at=MEM32(0x100A4);at<MEM32(0x100A8);at+=4){
        uint32_t w=MEM32(at),p=scale_placement(w);float rect[4];
        for(unsigned axis=0;axis<2;++axis){
            float origin=native_axis(p,axis,parent),size=MEMF(p+0xA4+axis*4),view=axis?MEMF(VY):MEMF(VX);
            float shift=scale_percent<=100?0:scale_anchor_shift(MEM32(p+(axis?0x94:0x9C)),origin,size,0,parent[axis+2],view);
            rect[axis]=shift;rect[axis+2]=parent[axis+2]+shift;
        }
        fixture_layout(w,rect);
    }
}
static void setup(unsigned which,float height){
    memset(memory,0,sizeof memory);memset(layers,0,sizeof layers);live=1;missing=0;
    viewport_scratch=modal_widget=0;active_case=&cases[which];
    MEMF(VX)=(float)(1707.0*(double)height/768.0);MEMF(VY)=height;MEMF(PX)=600;MEMF(PY)=270;
    make_window(0x10000,0x20000,"root",0,0,MEMF(VX),768);
    MEM32(0x100A4)=0x60000;MEM32(0x100A8)=0x60000+4*active_case->count;
    title_widget=paper_widget=body_widget=list_widget=action=erase=menu=cancel=0;
    for(unsigned i=0;i<active_case->count;++i){
        const fixture_row *row=&active_case->rows[i];uint32_t w=0x11000+0x1000*i,p=0x30000+0x1000*i;
        float height_row=row->title?(HOF&&height<700?34.f:36.f):row->v[1][1];
        make_window(w,p,row->name,row->v[0][0],row->v[0][1],row->v[1][0],height_row);
        for(unsigned axis=0;axis<2;++axis){
            MEM32(p+(axis?0x94:0x9C))=row->mode[axis];
            MEMF(p+0xB0+axis*4)=row->v[2][axis];MEMF(p+0xBC+axis*4)=row->v[3][axis];
        }
        MEM8(p+0x70)=(uint8_t)row->visible;MEM32(0x60000+4*i)=w;
        if(row->title)title_widget=w;
        if(row->v[1][0]==1024&&row->v[1][1]==768)paper_widget=w;
        if(row->v[1][0]==624&&row->v[1][1]==574)body_widget=w;
        if(!strcmp(row->name,"saveslist"))list_widget=w;
        if(!strcmp(row->name,"load")||!strcmp(row->name,"save")||!strcmp(row->name,"replay"))action=w;
        if(!strcmp(row->name,"delete"))erase=w;
        if(row->v[1][0]==328)menu=w;
        if(!strcmp(row->name,"cancel"))cancel=w;
    }
    assert(title_widget&&paper_widget&&body_widget&&list_widget&&action&&erase&&menu&&cancel);
    uint32_t cml=title_widget+0x400;MEM32(title_widget+0x118)=cml;MEM32(cml)=title_widget+0x500;MEM32(title_widget+0x534)=0x1234;
    MEM32(cml+0xC)=140;MEM32(cml+0x10)=13;MEMF(title_widget+0x11C)=123.25f;MEMF(title_widget+0x120)=456.5f;
    /* A future unnamed body_widget control and an invisible sibling are deliberately
       absent from any production name whitelist. */
    extra=0x50000;hidden=0x51000;hit=0x52000;
    make_window(extra,0x54000,"future-control",64,150,100,30);
    MEM32(0x5409C)=MEM32(0x54094)=1;MEMF(0x54088)=-265;MEMF(0x5408C)=-219;
    make_window(hidden,0x55000,"hidden",0,180,100,30);MEM8(0x55070)=0;
    MEM32(0x5509C)=MEM32(0x55094)=1;MEMF(0x55088)=-265;MEMF(0x5508C)=-189;
    make_window(hit,0x56000,"save-row",12,17,100,25);MEM32(hit+0x28)=list_widget;
    MEM32(list_widget+0xA4)=0x61000;MEM32(list_widget+0xA8)=0x61004;MEM32(0x61000)=hit;
    MEM32(0x60000+4*active_case->count)=extra;MEM32(0x60004+4*active_case->count)=hidden;MEM32(0x100A8)+=8;
    ordinary_fit();
    /* A previous pump recorded this root, plus a column that belongs to another root. */
    load_column_count=2;
    load_column[0].window=0xDEADu;load_column[0].placement=0xBEEFu;load_column[0].root=0x10000;load_column[0].extra=1.f;
    load_column[1].window=0x1111;load_column[1].placement=0x2222;load_column[1].root=0x9999;load_column[1].extra=9.f;
    const float ref[4]={0,0,1024,768};
    expected_top=fmaxf(49,native_axis(scale_placement(title_widget),1,ref));
    expected_delta=scale_percent<=100?0:fmaxf(0,expected_top-MEMF(title_widget+0x68));
    float body_left=MEMF(body_widget+0x64),body_right=body_left+624;
    for(unsigned i=0;i<active_case->count+2;++i){
        uint32_t w=MEM32(0x60000+4*i),p=scale_placement(w);
        float centre=MEMF(w+0x64)+MEMF(p+0xA4)*.5f;
        original_y[i]=expected_y[i]=MEMF(w+0x68);
        if(w!=paper_widget&&MEM8(p+0x70)&&centre>=body_left&&centre<=body_right&&MEMF(w+0x68)>=MEMF(title_widget+0x68))
            expected_y[i]+=expected_delta;
    }
}
static void check(void){
    for(unsigned i=0;i<active_case->count+2;++i){
        uint32_t w=MEM32(0x60000+4*i);near(MEMF(w+0x68),expected_y[i]);
        if(w!=paper_widget&&w!=body_widget&&MEM8(scale_placement(w)+0x70))
            assert(MEMF(w+0x68)>=0&&MEMF(w+0x68)+MEMF(scale_placement(w)+0xA8)<=MEMF(VY)+.05f);
    }
    near(MEMF(hit+0x68),MEMF(list_widget+0x68)+17);near(MEMF(hit+0xE0),MEMF(list_widget+0x68));
    near(MEMF(title_widget+0x84),.75f);near(MEMF(title_widget+0x88),.5f);
    near(MEMF(title_widget+0x11C),123.25f);near(MEMF(title_widget+0x120),456.5f);
    near(MEMF(paper_widget+0x68),0);
    if(scale_percent>100){assert(MEMF(title_widget+0x68)>=expected_top-.05f);assert(MEMF(title_widget+0x68)<MEMF(body_widget+0x68));}
}
static void frame(void){scale_load_layer_title(0x10000,MEMF(VX),MEMF(VY));check();}
/* After the draw pass, anchor must treat column Y (fitted target + body shift) as placed. */
static void column_stays_placed(void){
    assert(expected_delta>20.f);
    int kept=0,stale=0,same=0,saw_action=0;
    for(unsigned i=0;i<load_column_count;++i){
        if(load_column[i].window==0xDEADu)stale=1;
        if(load_column[i].window==0x1111&&load_column[i].placement==0x2222&&load_column[i].root==0x9999&&
           fabsf(load_column[i].extra-9.f)<.01f)kept=1;
        if(load_column[i].root!=0x10000)continue;
        ++same;
        assert(fabsf(load_column[i].extra-expected_delta)<.05f);
        assert(fabsf(scale_load_column_extra(load_column[i].window,load_column[i].placement,0x10000)-expected_delta)<.05f);
        int found=0;
        for(unsigned k=0;k<active_case->count+2;++k){
            uint32_t w=MEM32(0x60000+4*k);
            if(w!=load_column[i].window)continue;
            found=1;
            assert(scale_placement(w)==load_column[i].placement);
            /* position+shift is the fitted Y captured before the body move. */
            float anchor_y=original_y[k]+load_column[i].extra;
            assert(fabsf(MEMF(w+0x68)-anchor_y)<=.05f);
            if(w==action)saw_action=1;
        }
        assert(found);
    }
    assert(kept&&!stale&&same>0&&saw_action);
    assert(fabsf(scale_load_column_extra(0x1111,0x2222,0x9999)-9.f)<.01f);
    assert(scale_load_column_extra(action,scale_placement(action),0x9999)==0.f);
    assert(scale_load_column_extra(paper_widget,scale_placement(paper_widget),0x10000)==0.f);
    assert(scale_load_column_extra(menu,scale_placement(menu),0x10000)==0.f);
}
static void draw(void){
    assert(!memcmp(&machine,&draw_input,sizeof machine));check();++draws;
    machine.gp[0]=0x12345678;machine.flags=0x246;machine.fp[2]=1.25;g_esp+=8;draw_output=machine;
}
static void draw_frame(int modal){
    float width=MEMF(VX),height=MEMF(VY);MEMF(VX)=1707;MEMF(VY)=768;
    memset(&machine,0,sizeof machine);g_ecx=0x100F8;g_esp=0x80000;draw_input=machine;
    MEM32(g_ecx)=0x9000;MEM32(0x9038)=0x9100;
    layers[0]=(scale_layer){.screen=0x80000,.root=0x100F8,.window=g_ecx,.type=1,.width=width,.height=height,.requested=200,.percent=110};
    layer_draw_hooks[0].method=0x9100;layer_draw_hooks[0].original=draw;
    if(modal){layers[0].window=0;layers[0].root=0x700F8;layers[0].modal.window=g_ecx;
        layers[0].modal.widget=modal_widget=0x10000;layers[0].modal.width=width;layers[0].modal.height=height;}
    unsigned before=draws;scale_layer_draw();assert(draws==before+1);
    assert(!memcmp(&machine,&draw_output,sizeof machine));near(MEMF(VX),1707);near(MEMF(VY),768);
    assert(!preparing_layer&&!drawing_layer);MEMF(VX)=width;MEMF(VY)=height;
    /* Native re-layout between pumps must be repaired even after the layer's
       preparation epoch is settled, and on a modal's independent canvas. */
    ordinary_fit();draw_input=machine;before=draws;scale_layer_draw();assert(draws==before+1);check();
}
int main(void){
    setvbuf(stdout,NULL,_IONBF,0);
    fixture_log("");
    for(unsigned which=0;which<sizeof cases/sizeof *cases;++which){
        for(unsigned pass=0;pass<3;++pass){
            scale_percent=pass==1?200:100;setup(which,pass==1?(HOF?673.684204f:698.181824f):768);
            memcpy(snapshot,memory,sizeof memory);frame();
            if(scale_percent<=100)assert(!memcmp(snapshot,memory,sizeof memory));
            printf("GEOMETRY %s ui=%d canvas=%.6fx%.6f shift=%.3f paper_widget=%.3f title_widget=%.3f body_widget=%.3f..%.3f list_widget=%.3f..%.3f action=%.3f..%.3f\n",
                active_case->name,scale_percent,MEMF(VX),MEMF(VY),expected_delta,MEMF(paper_widget+0x68),MEMF(title_widget+0x68),
                MEMF(body_widget+0x68),MEMF(body_widget+0x68)+574,MEMF(list_widget+0x68),MEMF(list_widget+0x68)+MEMF(scale_placement(list_widget)+0xA8),
                MEMF(action+0x68),MEMF(action+0x68)+34);
            unsigned placed=layouts;for(unsigned i=0;i<64;++i)frame();assert(layouts==placed);
            if(scale_percent>100)column_stays_placed();
            uint32_t original_cml=MEM32(title_widget+0x118);
            assert(!memcmp(GPTR(original_cml),snapshot+original_cml,0x20));
            for(unsigned i=0;i<active_case->count+2;++i){
                uint32_t p=scale_placement(MEM32(0x60000+4*i));
                assert(!memcmp(GPTR(p),snapshot+p,0xC4));
            }
            MEM8(0x55070)=1;expected_y[active_case->count+1]+=expected_delta;frame();
            for(unsigned i=0;i<8;++i){ordinary_fit();frame();}
            /* New CML and COW placement identities cannot retain an old delta. */
            uint32_t cml=MEM32(title_widget+0x118);memcpy(GPTR(0x58000),GPTR(cml),0x20);MEM32(title_widget+0x118)=0x58000;
            uint32_t p=scale_placement(list_widget);memcpy(GPTR(0x59000),GPTR(p),0x300);MEM32(list_widget+0x140)=0x59000;
            frame();check();
        }
        for(int request=101;request<=200;++request){
            scale_percent=request;float limit=HOF?114.f:110.f;
            setup(which,76800.f/fminf((float)request,limit));frame();
            unsigned placed=layouts;frame();assert(layouts==placed);
        }
        /* Scenario's fit107 canvas, the Load fits, Save's possible fit112,
           and a smaller canvas that clips only decorative borders. */
        const float alternate_heights[]={717.757019f,698.181824f,685.714294f,673.684204f,650.f};
        scale_percent=200;
        for(unsigned i=0;i<sizeof alternate_heights/sizeof *alternate_heights;++i){
            setup(which,alternate_heights[i]);frame();
        }
        setup(which,HOF?673.684204f:698.181824f);draw_frame(0);
        setup(which,HOF?673.684204f:698.181824f);draw_frame(1);
    }
    /* Reject malformed topology, missing methods, impossible interactive bounds
       and unrelated screens before applying any partial group translation. */
    scale_percent=200;setup(0,698.181824f);unsigned placed=layouts;
    MEM32(0x100A8)+=1;scale_load_layer_title(0x10000,MEMF(VX),MEMF(VY));assert(layouts==placed);
    setup(0,698.181824f);missing=1;scale_load_layer_title(0x10000,MEMF(VX),MEMF(VY));assert(layouts==placed);missing=0;
    setup(0,600);scale_load_layer_title(0x10000,MEMF(VX),MEMF(VY));assert(layouts==placed);
    setup(0,698.181824f);MEMF(scale_placement(paper_widget)+0xA4)=1023;
    scale_load_layer_title(0x10000,MEMF(VX),MEMF(VY));assert(layouts==placed);
    setup(0,698.181824f);MEMF(scale_placement(extra)+0x8C)=NAN;
    scale_load_layer_title(0x10000,MEMF(VX),MEMF(VY));assert(layouts==placed);
    setup(0,698.181824f);MEM32(title_widget+0x118)=0;
    scale_load_layer_title(0x10000,MEMF(VX),MEMF(VY));assert(layouts==placed);
    /* A border may clip while interactive controls still fit completely. */
    setup(0,650);frame();assert(MEMF(body_widget+0x68)+574>650);
    setup(0,698.181824f);placed=layouts;replace_placement=1;scale_load_layer_title(0x10000,MEMF(VX),MEMF(VY));assert(layouts==placed+1);placed=layouts;
    setup(0,698.181824f);replace_vector=1;scale_load_layer_title(0x10000,MEMF(VX),MEMF(VY));assert(layouts==placed+1);
    assert(measures&&reanchors&&draws);
    puts("PASS UI100 bytes; all family resources/scales; native CML/cache/fades; list_widget row hit/cached-parent; repeated frames/reanchor/COW; layer/modal canvas and guest ABI; bounded failures");
    return 0;
}
