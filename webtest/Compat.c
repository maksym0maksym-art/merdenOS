/* Regression suite for MerdenBrowser, runs on a host without a kernel. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include "web.h"
const uint8_t font8x18[256][18]={{0}};
void *web_raw_alloc(uint32_t n){return malloc(n);}
void web_raw_free(void *p){free(p);}
static uint32_t now;
static int requests;
static uint32_t clock_ms(void *u){(void)u;return now;}
static void log_msg(void *u,int level,const char *m){(void)u;fprintf(stderr,"[%d] %s\n",level,m);}
static int fetch(void *u,const char *url,char *buf,int cap){
    (void)u; assert(!strcmp(url,"https://example.test/base.css")); requests++;
    const char *css=".ext{background:#010203}";
    if(cap<(int)strlen(css))return -1;
    memcpy(buf,css,strlen(css));return (int)strlen(css);
}
static wnode *node(wpage *p,const char *id){wnode*n=wpage_by_id(p,id);assert(n);return n;}
static void attr(wpage*p,const char*id,const char*k,const char*v){const char *a=dom_attr(node(p,id),k);assert(a&&strcmp(a,v)==0);}
int main(void){
    webhost_t h={fetch,0,log_msg,clock_ms,0,0};
    const char *html=
      "<!doctype html><html><head><link rel='stylesheet' href='/base.css'>"
      "<style>:root{--ink:#123456}.scope{--ink:#abcdef}"
      ".card{color:var(--ink);width:calc(50vw - 20px);height:10vh}"
      "#a{margin-left:clamp(5px,2vw,18px)}"
      "@media (max-width:600px){.card{width:90px}}"
      "@media (min-width:601px) and (orientation:landscape){.card{height:20vh}}"
      "li:nth-child(2n+1){color:#111111} #first ~ li{background:#222222}"
      "[data-tags~=hello]{padding-left:7px}"
      ".flex{display:flex;width:300px;gap:8px 12px}.flex div{flex:1 1 0px}"
      "</style></head><body>"
      "<div id='a' class='card ext'></div><div class='scope'><div id='b' class='card'></div></div>"
      "<ul><li id='first'>1</li><li id='second' data-tags='hi hello'>2</li><li id='third'>3</li></ul>"
      "<div class='flex'><div id='f1'></div><div id='f2'></div></div>"
      "<div id='out'></div><button id='btn'>Click</button>"
      "<script>"
      "var out=document.getElementById('out');var btn=document.getElementById('btn');"
      "function eq(a,b){if(a!==b)throw new Error('assertion '+a+' != '+b);}"
      "eq(document.querySelector('html').tagName,'HTML');"
      "eq(typeof globalThis,'object');eq([1,2,3].at(-1),3);eq('abc'.at(-1),'c');"
      "eq(matchMedia('(max-width:600px)').matches,true);"
      "eq(getComputedStyle(document.getElementById('a')).height,'40px');"
      "var order='';queueMicrotask(function(){order+='m';});order+='s';"
      "Promise.resolve(3).then(function(x){eq(x,3);order+='p';return 5;}).then(function(x){eq(x,5);out.setAttribute('promise',order);});"
      "Promise.reject('bad').catch(function(e){eq(e,'bad');out.setAttribute('rejected','yes');});"
      "Promise.all([Promise.resolve(1),2]).then(function(v){eq(v[0]+v[1],3);out.setAttribute('all','yes');});"
      "var r=function(){throw new Error('removed listener called');};btn.addEventListener('click',r);btn.removeEventListener('click',r);"
      "btn.addEventListener('click',function(e){eq(e.currentTarget,btn);e.preventDefault();eq(e.defaultPrevented,true);out.setAttribute('clicked','yes');});"
      "document.addEventListener('DOMContentLoaded',function(e){eq(e.type,'DOMContentLoaded');eq(document.readyState,'interactive');order+='d';out.setAttribute('ready','yes');});"
      "window.addEventListener('load',function(){eq(document.readyState,'complete');eq(order,'smpd');out.setAttribute('loaded','yes');});"
      "out.style.setProperty('color','red');out.style.setProperty('color','blue');eq(out.style.getPropertyValue('color'),'blue');"
      "eq(out.style.removeProperty('color'),'blue');eq(out.style.getPropertyValue('color'),'');"
      "</script></body></html>";
    wpage *pg=wpage_new(&h); assert(pg);
    wpage_viewport(pg,500,400);
    assert(wpage_load(pg,html,(int)strlen(html),"https://example.test/")==0);
    wpage_layout(pg,500);
    assert(!pg->js_errors);
    assert(node(pg,"a")->st.color==0x123456);
    assert(node(pg,"b")->st.color==0xabcdef);
    assert(node(pg,"a")->st.width==90);
    assert(node(pg,"a")->st.height==40);
    assert(node(pg,"a")->st.ml==10);
    assert(node(pg,"a")->st.bg==0x010203);
    assert(node(pg,"first")->st.color==0x111111);
    assert(node(pg,"third")->st.color==0x111111);
    assert(node(pg,"second")->st.bg==0x222222);
    assert(node(pg,"second")->st.pl==7);
    assert(node(pg,"f1")->bw_==144 && node(pg,"f2")->bw_==144);
    attr(pg,"out","promise","smp");attr(pg,"out","rejected","yes");attr(pg,"out","all","yes");attr(pg,"out","ready","yes");attr(pg,"out","loaded","yes");
    js_run_handlers(pg,node(pg,"btn"),WEV_CLICK,0);
    attr(pg,"out","clicked","yes");assert(js_event_prevented(pg));assert(!pg->js_errors);
    wpage_viewport(pg,1000,500);wpage_relayout_if_needed(pg,1000);
    assert(node(pg,"a")->st.width==480);assert(node(pg,"a")->st.height==100);assert(node(pg,"a")->st.ml==18);
    uint32_t olddoc=pg->doc.used, oldcss=pg->css.used;
    for(int i=0;i<100;i++){pg->need_style=1;wpage_layout(pg,1000);}
    assert(pg->doc.used==olddoc);assert(pg->css.used==oldcss);assert(requests==1);
    assert(!pg->css.overflow && !pg->doc.overflow && !pg->js.overflow);
    fprintf(stderr,"PASS: media, math, scoped vars, selectors, flex, Promise, event order, DOM, 100 stable recascades, 1 fetch\n");
    wpage_free(pg);return 0;
}
