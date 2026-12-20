#version 460
#define D9_PIXEL 1
layout(location=0) in vec4 varyings[12];
layout(location=0) out vec4 colors[4];

vec4 varyingD9(int i) {
    if(params[4].w>0.5 && i>=2 && i<10) return vec4(gl_PointCoord,0.0,1.0);
    switch(i) {
    case 0: return varyings[0];
    case 1: return varyings[1];
    case 2: return varyings[2];
    case 3: return varyings[3];
    case 4: return varyings[4];
    case 5: return varyings[5];
    case 6: return varyings[6];
    case 7: return varyings[7];
    case 8: return varyings[8];
    case 9: return varyings[9];
    case 10: return varyings[10];
    case 11: return varyings[11];
    default: return vec4(0.0);
    }
}
vec4 texcoordD9(uint slot) { return varyingD9(int(slot)+2); }

vec4 sampleD9(uint slot, vec4 coord, bool explicitLod, bool projected, bool bias) {
    uint n=slot&15u, flags=uniformComponent(sampleFlags[n>>2u],n&3u), kind=flags&3u;
    if((flags&4u)!=0u) return vec4(0.0,0.0,0.0,1.0);
    uvec2 handle=uvec2(uniformComponent(handles[n>>2u],n&3u),0u);
    if(projected) coord.xyz/=coord.w;
    float lod=uniformComponent(lodBias[n>>2u],n&3u)+(bias?coord.w:0.0);
    vec4 color;
    if(kind==1u) color=explicitLod?textureLod(samplerCube(handle),coord.xyz,coord.w):texture(samplerCube(handle),coord.xyz,lod);
    else if(kind==2u) color=explicitLod?textureLod(sampler3D(handle),coord.xyz,coord.w):texture(sampler3D(handle),coord.xyz,lod);
    else if(kind==3u) {
        vec3 depthCoord=vec3(coord.xy,clamp(coord.z,0.0,1.0));
        float depth=explicitLod?textureLod(sampler2DShadow(handle),depthCoord,coord.w):
                                texture(sampler2DShadow(handle),depthCoord,lod);
        color=vec4(vec3(depth),1.0);
    }
    else {
        if((flags&16u)!=0u) coord.y=1.0-coord.y;
        color=explicitLod?textureLod(sampler2D(handle),coord.xy,coord.w):texture(sampler2D(handle),coord.xy,lod);
    }
    return (flags&8u)!=0u?vec4(0.0,0.0,0.0,color.a):color;
}

vec4 fixedArg(uint arg, vec4 textureColor, vec4 diffuse) {
    uint source=arg&15u;
    vec4 value=source==0u || source==1u?diffuse:source==2u?textureColor:
               source==3u?params[7]:source==4u?varyings[1]:params[7];
    if((arg&32u)!=0u) value=vec4(value.a);
    if((arg&16u)!=0u) value=vec4(1.0)-value;
    return value;
}
vec4 fixedOp(uint op, vec4 a, vec4 b) {
    if(op==2u) return a;
    if(op==3u) return b;
    if(op==4u) return a*b;
    if(op==5u) return clamp(2.0*a*b,0.0,1.0);
    if(op==6u) return clamp(4.0*a*b,0.0,1.0);
    if(op==7u) return clamp(a+b,0.0,1.0);
    if(op==8u) return clamp(a+b-0.5,0.0,1.0);
    if(op==9u) return clamp(2.0*(a+b-0.5),0.0,1.0);
    if(op==10u) return clamp(a-b,0.0,1.0);
    if(op==11u) return clamp(a+b*(1.0-a),0.0,1.0);
    return a;
}

#ifdef D9_FIXED
vec4 stageArg(int arg, int stage, vec4 tex, vec4 current, vec4 temp) {
    int source=arg&15;
    vec4 v=source==0?varyings[0]:source==1?current:source==2?tex:
           source==3?params[7]:source==4?varyings[1]:source==5?temp:fc[stage];
    if((arg&32)!=0) v=vec4(v.a);
    if((arg&16)!=0) v=vec4(1.0)-v;
    return v;
}
vec4 stageOp(int op, vec4 a, vec4 b, vec4 c, vec4 tex, vec4 current) {
    if(op<=1) return current;
    if(op<=11) return fixedOp(uint(op),a,b);
    if(op==12) return mix(b,a,varyings[0].a);
    if(op==13) return mix(b,a,tex.a);
    if(op==14) return mix(b,a,params[7].a);
    if(op==15) return a+b*(1.0-tex.a);
    if(op==16) return mix(b,a,current.a);
    if(op==18) return a+b*a.a;
    if(op==19) return a*b+vec4(a.a);
    if(op==20) return a+b*(1.0-a.a);
    if(op==21) return (vec4(1.0)-a)*b+vec4(a.a);
    if(op==24) return vec4(clamp(dot(2.0*a.rgb-1.0,2.0*b.rgb-1.0),0.0,1.0));
    if(op==25) return a*b+c;
    if(op==26) return mix(b,a,c);
    return current;
}
vec4 fixedStages() {
    vec4 current=varyings[0], temp=vec4(0.0);
    vec2 bumpOffset=vec2(0.0);
    float bumpLuminance=1.0;
#ifdef D9_SINGLE_STAGE
    const int stageCount=1;
#else
    const int stageCount=8;
#endif
    for(int stage=0;stage<stageCount;++stage) {
        ivec4 x=ic[stage*2], y=ic[stage*2+1];
        if(x.x<=1) break;
        uint flags=uniformComponent(bc[stage>>2],uint(stage&3));
        vec4 tex=vec4(1.0);
        if((flags&0x10000u)!=0u) {
            vec4 uv=varyingD9(stage+2);
            int count=int(flags&7u);
            if(params[4].w<0.5 && (flags&0x100u)!=0u && count>=2 && count<=4) {
                float q=uv[count-1];
                uv.xyz/=q;
            }
            uv.xy+=bumpOffset;
            tex=sampleD9(uint(stage),uv,false,false,false);
            tex.rgb*=bumpLuminance;
        }
        bumpOffset=vec2(0.0);
        bumpLuminance=1.0;
        if(x.x==22 || x.x==23) {
            vec4 m=fc[8+stage*2];
            bumpOffset=vec2(dot(tex.xy,m.xz),dot(tex.xy,m.yw));
            if(x.x==23) {
                vec2 scaleOffset=fc[9+stage*2].xy;
                bumpLuminance=tex.z*scaleOffset.x+scaleOffset.y;
            }
            continue;
        }
        vec4 a=stageArg(x.y,stage,tex,current,temp), b=stageArg(x.z,stage,tex,current,temp);
        vec4 c=stageArg(y.z,stage,tex,current,temp);
        vec4 rgb=stageOp(x.x,a,b,c,tex,current);
        vec4 aa=stageArg(y.x,stage,tex,current,temp), ab=stageArg(y.y,stage,tex,current,temp);
        vec4 ac=stageArg(y.w&255,stage,tex,current,temp);
        vec4 alpha=stageOp(x.w,aa,ab,ac,tex,current);
        // DOTPRODUCT3 color operations also supply alpha. An alpha-only
        // DOTPRODUCT3 uses the RGB components of its selected arguments.
        if(x.x==24) alpha=rgb;
        else if(x.w==24) alpha=stageOp(24,aa,ab,ac,tex,current);
        vec4 result=clamp(vec4(rgb.rgb,alpha.a),0.0,1.0);
        if((y.w>>8)==5) temp=result; else current=result;
    }
    if(params[4].z>0.5) current.rgb=clamp(current.rgb+varyings[1].rgb,0.0,1.0);
    return current;
}
#endif

void main() {
#ifdef D9_FAST
    vec4 outputs[4];
    for(int i=0;i<4;++i) outputs[i]=vec4(0.0);
#ifdef D9_FIXED
    outputs[0]=fixedStages();
#else
    uint mode=uint(params[7].x);
    if(mode==1u) outputs[0]=varyingD9(int(params[7].z));
    else {
        outputs[0]=sampleD9(uint(params[7].w),varyingD9(int(params[7].y)),false,false,false);
        if(mode==3u) outputs[0]*=varyingD9(int(params[7].z));
    }
#endif
#else
    for(int i=0;i<16;++i) v[i]=vec4(0.0);
    for(int i=0;i<8;++i) t[i]=varyingD9(i+2);
    for(int i=0;i<12;++i) v[i]=varyingD9(i);
    v[14]=vec4(gl_FragCoord.xy-vec2(0.5),0.0,0.0);
    v[15]=vec4(gl_FrontFacing?1.0:-1.0,0.0,0.0,0.0);
    if(params[5].x>0.5) {
        for(int i=1;i<16;++i) outputs[i]=vec4(0.0);
        vec4 diffuse=varyings[0];
        vec4 tex=(sampleFlags[0].x&4u)!=0u?vec4(1.0):sampleD9(0u,varyingD9(2),false,false,false);
        uint op=uint(params[5].y), alphaOp=uint(params[6].x);
        vec4 rgb=fixedOp(op,fixedArg(uint(params[5].z),tex,diffuse),fixedArg(uint(params[5].w),tex,diffuse));
        vec4 alpha=fixedOp(alphaOp,fixedArg(uint(params[6].y),tex,diffuse),fixedArg(uint(params[6].z),tex,diffuse));
        outputs[0]=op==1u?diffuse:vec4(rgb.rgb,alphaOp==1u?diffuse.a:alpha.a);
    } else executeD9(uint(params[0].z),true);
    if(params[4].y==1.0) outputs[0]=clamp(r[0],0.0,1.0);
#endif
    // params[1] contains alpha-test enable, comparison function, reference.
    if(params[1].x>0.5) {
        float a=floor(clamp(outputs[0].a,0.0,1.0)*255.0+0.5);
        uint f=uint(params[1].y);
        float ref=params[1].z;
        bool pass=f==8u || (f==2u && a<ref) || (f==3u && a==ref) ||
          (f==4u && a<=ref) || (f==5u && a>ref) || (f==6u && a!=ref) || (f==7u && a>=ref);
        if(!pass) discard;
    }
    if(params[1].w>0.5) {
        float f=varyings[10].x, z=abs(varyings[11].x);
        if(params[3].x==1.0) f=exp(-params[3].w*z);
        else if(params[3].x==2.0) {float d=params[3].w*z; f=exp(-d*d);}
        else if(params[3].x==3.0) f=params[3].z!=params[3].y?(params[3].z-z)/(params[3].z-params[3].y):0.0;
        outputs[0].rgb=mix(params[2].rgb,outputs[0].rgb,clamp(f,0.0,1.0));
    }
    for(int i=0;i<4;++i) {
        if(params[4].x>0.5) {
            vec3 c=clamp(outputs[i].rgb,0.0,1.0);
            outputs[i].rgb=mix(1.055*pow(c,vec3(1.0/2.4))-0.055,12.92*c,lessThanEqual(c,vec3(0.0031308)));
        }
    }
    colors[0]=outputs[0];
    colors[1]=outputs[1];
    colors[2]=outputs[2];
    colors[3]=outputs[3];
#ifdef D9_DEPTH
    gl_FragDepth=outputs[4].x;
#endif
}
