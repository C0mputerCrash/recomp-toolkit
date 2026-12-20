// Shared by the offline UAM-compiled vertex and fragment shaders.
// Instructions are six uvec4 records. Register types and opcodes match shader_ir.h.
layout(std430, binding=0) readonly buffer Code { uvec4 code[]; };
layout(std140, binding=0) uniform Constants {
    vec4 fc[512];
};

#ifndef D9_PIXEL
layout(location=0) in vec4 attributes[16];
layout(location=0) out vec4 varyings[12];

vec4 attributeD9(int i) {
    switch(i) {
    case 0: return attributes[0];
    case 1: return attributes[1];
    case 2: return attributes[2];
    case 3: return attributes[3];
    case 4: return attributes[4];
    case 5: return attributes[5];
    case 6: return attributes[6];
    case 7: return attributes[7];
    case 8: return attributes[8];
    case 9: return attributes[9];
    case 10: return attributes[10];
    case 11: return attributes[11];
    case 12: return attributes[12];
    case 13: return attributes[13];
    case 14: return attributes[14];
    case 15: return attributes[15];
    default: return vec4(0.0);
    }
}

void setVaryingD9(int i, vec4 v) {
    switch(i) {
    case 0: varyings[0]=v; break;
    case 1: varyings[1]=v; break;
    case 2: varyings[2]=v; break;
    case 3: varyings[3]=v; break;
    case 4: varyings[4]=v; break;
    case 5: varyings[5]=v; break;
    case 6: varyings[6]=v; break;
    case 7: varyings[7]=v; break;
    case 8: varyings[8]=v; break;
    case 9: varyings[9]=v; break;
    case 10: varyings[10]=v; break;
    case 11: varyings[11]=v; break;
    }
}
#endif
layout(std140, binding=1) uniform DrawState {
    ivec4 ic[16];
    uvec4 bc[4];
    vec4 params[8];
    uvec4 handles[4];
    uvec4 sampleFlags[4];
    vec4 lodBias[4];
};

uint uniformComponent(uvec4 v, uint i) {
    return i==0u?v.x:i==1u?v.y:i==2u?v.z:v.w;
}
int uniformComponent(ivec4 v, int i) {
    return i==0?v.x:i==1?v.y:i==2?v.z:v.w;
}
float uniformComponent(vec4 v, uint i) {
    return i==0u?v.x:i==1u?v.y:i==2u?v.z:v.w;
}

#if !defined(D9_FAST) && !defined(D9_FAST_VERTEX)
vec4 r[32], v[16], t[8], address;
vec4 outputs[16];
int loopAddress;

vec4 sourceValue(uvec4 s) {
    uint type=s.x, index=s.y;
    vec4 a=vec4(0.0);
    if(type==0u && index<32u) a=r[index];
    else if(type==1u && index<16u) a=v[index];
    else if(type==2u) {
        int i=int(index);
        if((s.w & 256u)!=0u)
            i+=(s.w&2048u)!=0u?loopAddress:int(address[(s.w>>9u)&3u]);
#ifdef D9_PIXEL
        a=fc[clamp(i,0,params[4].y>=3.0?223:31)];
#else
        a=fc[clamp(i,0,511)];
#endif
    }
    else if(type==3u) a=index<8u?t[index]:address;
    else if(type==18u) a=address;
    else if(type==7u && index<16u) a=vec4(ic[index]);
    else if(type==14u && index<16u) a=vec4((uniformComponent(bc[index>>2u],index&3u)!=0u)?1.0:0.0);
    uvec4 sw=(uvec4(s.z)>>uvec4(0u,2u,4u,6u))&3u;
    a=vec4(uniformComponent(a,sw.x),uniformComponent(a,sw.y),
           uniformComponent(a,sw.z),uniformComponent(a,sw.w));
    uint m=s.w&255u;
    if(m==1u) return -a;
    if(m==2u) return a-0.5;
    if(m==3u) return -(a-0.5);
    if(m==4u) return 2.0*a-1.0;
    if(m==5u) return -(2.0*a-1.0);
    if(m==6u) return 1.0-a;
    if(m==7u) return 2.0*a;
    if(m==8u) return -2.0*a;
    if(m==9u) return vec4(a.xy/a.z,a.zw);
    if(m==10u) return vec4(a.xy/a.w,a.zw);
    if(m==11u) return abs(a);
    if(m==12u) return -abs(a);
    if(m==13u) return vec4(equal(a,vec4(0.0)));
    return a;
}

vec4 arithmetic(uint op, vec4 a, vec4 b, vec4 c) {
    switch(op) {
    case 1u: case 46u: return a;
    case 2u: return a+b;
    case 3u: return a-b;
    case 4u: return a*b+c;
    case 5u: return a*b;
    case 6u: return vec4(1.0/a.x);
    case 7u: return vec4(inversesqrt(abs(a.x)));
    case 8u: return vec4(dot(a.xyz,b.xyz));
    case 9u: return vec4(dot(a,b));
    case 10u: return min(a,b);
    case 11u: return max(a,b);
    case 12u: return vec4(lessThan(a,b));
    case 13u: return vec4(greaterThanEqual(a,b));
    case 14u: return vec4(exp2(a.x));
    case 15u: return vec4(log2(abs(a.x)));
    case 78u:
        if(params[4].y==1.0) return vec4(exp2(floor(a.x)),fract(a.x),exp2(a.x),1.0);
        return vec4(exp2(a.x));
    case 79u:
        if(params[4].y==1.0) {
            float l=log2(abs(a.x));
            return vec4(floor(l),abs(a.x)/exp2(floor(l)),l,1.0);
        }
        return vec4(log2(abs(a.x)));
    case 16u: return vec4(1.0,max(a.x,0.0),a.x>0.0 && a.y>0.0?pow(a.y,clamp(a.w,-127.9961,127.9961)):0.0,1.0);
    case 17u: return vec4(1.0,a.y*b.y,a.z,b.w);
    case 18u: return mix(c,b,a);
    case 19u: return fract(a);
    case 32u: return vec4(abs(a.x)==0.0?(b.x==0.0?1.0:0.0):pow(abs(a.x),b.x));
    case 33u: return vec4(cross(a.xyz,b.xyz),0.0);
    case 34u: return sign(a);
    case 35u: return abs(a);
    case 36u: return length(a.xyz)>0.0?a/length(a.xyz):vec4(0.0);
    case 37u: return vec4(cos(a.x),sin(a.x),0.0,0.0);
    case 80u:
#ifdef D9_PIXEL
        if(params[4].y==1.0 && params[4].z==4.0)
            return mix(c,b,greaterThan(a,vec4(0.5)));
#endif
        return a.w>0.5?b:c;
    case 88u: return mix(c,b,greaterThanEqual(a,vec4(0.0)));
    case 90u: return vec4(dot(a.xy,b.xy)+c.x);
    default: return vec4(0.0);
    }
}

bool compareValues(uint control, float a, float b) {
    switch(control) {
    case 1u: return a>b;
    case 2u: return a==b;
    case 3u: return a>=b;
    case 4u: return a<b;
    case 5u: return a!=b;
    case 6u: return a<=b;
    default: return false;
    }
}

vec4 sampleD9(uint slot, vec4 coord, bool explicitLod, bool projected, bool bias);
#ifdef D9_PIXEL
vec4 texcoordD9(uint slot);
#endif

#ifndef D9_JIT
void storeD9(uvec4 d, vec4 value, bool pixel) {
    for(uint k=0u;k<4u;++k) if((d.z&(1u<<k))!=0u) {
        if(d.x==0u && d.y<32u) r[d.y][k]=value[k];
        else if(d.x==3u && pixel && d.y<8u) t[d.y][k]=value[k];
        else if(d.x==3u) address[k]=value[k];
        else if(d.x==4u && d.y<16u) outputs[d.y][k]=value[k];
    }
}
void executeD9(uint count, bool pixel) {
    for(int i=0;i<32;++i) r[i]=vec4(0.0);
    for(int i=0;i<16;++i) outputs[i]=vec4(0.0);
    if(pixel) outputs[0].a=1.0;
    else { outputs[11].x=1.0; outputs[12].x=params[0].w; }
    address=vec4(0.0);
    loopAddress=0;
    uint loopPc[8], loopEnd[8], loopRemaining[8], loopKind[8];
    int loopSaved[8], loopStep[8];
    int depth=0;
    uvec4 pairDest=uvec4(0u);
    vec4 pairValue=vec4(0.0);
#ifdef D9_PIXEL
    vec2 textureRows=vec2(0.0);
    uvec2 textureStages=uvec2(0u);
    uint textureRow=0u;
#endif
    uint pc=0u;
    // The CPU validates control flow and bounds the instruction budget.
    for(uint step=0u;step<65536u && pc<count;++step) {
        uint base=pc*6u;
        uvec4 h=code[base], d=code[base+1u];
        uint op=h.x;
        if(op==27u || op==38u) {
            vec4 n=sourceValue(code[base+(op==27u?3u:2u)]);
            uint repeats=uint(clamp(n.x,0.0,255.0));
            if(repeats==0u || depth>=8) {pc=h.w; continue;}
            loopPc[depth]=pc+1u; loopEnd[depth]=h.w; loopRemaining[depth]=repeats;
            loopKind[depth]=op; loopSaved[depth]=loopAddress; loopStep[depth]=int(n.z);
            if(op==27u) loopAddress=int(n.y);
            ++depth;
            ++pc; continue;
        }
        if(op==29u || op==39u) {
            if(depth>0) {
                int d=depth-1;
                --loopRemaining[d];
                if(loopRemaining[d]>0u) {
                    if(loopKind[d]==27u) loopAddress+=loopStep[d];
                    pc=loopPc[d];continue;
                }
                loopAddress=loopSaved[d]; --depth;
            }
            ++pc; continue;
        }
        if(op==40u || op==41u) {
            float a=sourceValue(code[base+2u]).x;
            bool cond=op==40u?a!=0.0:compareValues(h.y,a,sourceValue(code[base+3u]).x);
            pc=cond?pc+1u:h.w; continue;
        }
        if(op==42u) {pc=h.w;continue;}
        if(op==43u || op==0u) {++pc;continue;}
        if(op==44u || op==45u) {
            bool take=op==44u || compareValues(h.y,sourceValue(code[base+2u]).x,sourceValue(code[base+3u]).x);
            if(take && depth>0) {
                --depth; pc=loopEnd[depth]; loopAddress=loopSaved[depth]; continue;
            }
            ++pc;continue;
        }
        vec4 a=sourceValue(code[base+2u]), b=sourceValue(code[base+3u]), c=sourceValue(code[base+4u]);
        vec4 value;
        if(op>=20u && op<=24u) {
            uint rows=(op==20u || op==22u)?4u:(op==24u?2u:3u);
            bool four=op==20u || op==21u;
            value=vec4(0.0);
            for(uint row=0u;row<rows;++row) {
                uvec4 s=code[base+3u]; s.y+=row;
                vec4 m=sourceValue(s);
                value[row]=four?dot(a,m):dot(a.xyz,m.xyz);
            }
        } else if(op==66u || op==95u) {
            uint slot=d.w>>16u;
            value=sampleD9(slot,a,op==95u,h.y==1u,h.y==2u);
        }
#ifdef D9_PIXEL
        else if(op==65u) {
            if(any(lessThan(a.xyz,vec3(0.0)))) discard;
            ++pc;continue;
        } else if(op==64u) {
            value=h.z!=0u?a:vec4(clamp(texcoordD9(d.y).xyz,0.0,1.0),1.0);
        } else if(op==69u || op==70u || op==82u) {
            vec4 uv=op==69u?vec4(a.w,a.x,0.0,1.0):
                    op==70u?vec4(a.y,a.z,0.0,1.0):vec4(a.xyz,1.0);
            value=sampleD9(d.y,uv,false,false,false);
        } else if(op==83u || op==85u || op==71u || op==73u ||
                  op==72u || op==74u || op==76u || op==77u || op==86u) {
            float row=dot(texcoordD9(d.y).xyz,a.xyz);
            if(op==71u || op==73u) {
                textureRows[textureRow]=row;
                textureStages[textureRow++]=d.y;
                ++pc;continue;
            }
            vec3 coord=vec3(textureRows,row);
            if(op==85u) value=vec4(row);
            else if(op==83u) value=sampleD9(d.y,vec4(row,0.0,0.0,1.0),false,false,false);
            else if(op==72u) value=sampleD9(d.y,vec4(textureRows.x,row,0.0,1.0),false,false,false);
            else if(op==86u) value=vec4(coord,1.0);
            else if(op==76u || op==77u) {
                vec3 eye=op==76u?b.xyz:vec3(texcoordD9(textureStages.x).w,
                    texcoordD9(textureStages.y).w,texcoordD9(d.y).w);
                vec3 reflected=2.0*dot(coord,eye)/max(dot(coord,coord),1e-12)*coord-eye;
                value=sampleD9(d.y,vec4(reflected,1.0),false,false,false);
            } else value=sampleD9(d.y,vec4(coord,1.0),false,false,false);
            textureRow=0u;
        } else if(op==91u) value=dFdx(a);
        else if(op==92u) value=dFdy(a);
#endif
        else value=arithmetic(op,a,b,c);
        int shift=int(d.w<<24u)>>24;
        value*=exp2(float(shift));
        if((d.w&256u)!=0u) value=clamp(value,0.0,1.0);
        if(d.x==3u && !pixel) value=sign(value)*floor(abs(value)+0.5);
        if((h.z&0x80000000u)!=0u) {pairDest=d;pairValue=value;++pc;continue;}
        if((h.z&0x40000000u)!=0u) storeD9(pairDest,pairValue,pixel);
        storeD9(d,value,pixel);
        ++pc;
    }
}
#endif
#endif
