#version 460
// Deko uses zero-to-one clip depth. params[0].xy is the D3D9 half-pixel correction.
layout(location=0) in vec4 attributes[16];
layout(location=0) out vec4 varyings[12];

vec4 sampleD9(uint slot, vec4 coord, bool explicitLod, bool projected, bool bias) {
    uint n=slot&15u, flags=sampleFlags[n>>2u][n&3u], kind=flags&3u;
    if((flags&4u)!=0u) return vec4(0.0,0.0,0.0,1.0);
    uvec2 handle=uvec2(handles[n>>2u][n&3u],0u);
    if(projected) coord.xyz/=coord.w;
    vec4 color;
    if(kind==1u) color=textureLod(samplerCube(handle),coord.xyz,coord.w);
    else if(kind==2u) color=textureLod(sampler3D(handle),coord.xyz,coord.w);
    else color=textureLod(sampler2D(handle),coord.xy,coord.w);
    return (flags&8u)!=0u?vec4(0.0,0.0,0.0,color.a):color;
}

void main() {
    for(int i=0;i<16;++i) v[i]=attributes[i];
    if(params[5].x>0.5) {
        vec4 p=v[0];
        vec2 xy=(p.xy-params[6].xy+vec2(0.5))*2.0/params[6].zw;
        float w=p.w!=0.0?1.0/p.w:1.0;
        gl_Position=vec4((xy.x-1.0)*w,(1.0-xy.y)*w,p.z*w,w);
        varyings[0]=params[5].y>0.5?v[1]:vec4(1.0);
        varyings[1]=params[5].z>0.5?v[2]:vec4(0.0);
        for(int i=0;i<8;++i) varyings[i+2]=v[i+3];
        varyings[10]=vec4(1.0); varyings[11]=vec4(p.z);
        return;
    }
    executeD9(uint(params[0].z),false);
    gl_Position=outputs[0];
    gl_Position.xy+=params[0].xy*gl_Position.w;
    for(int i=0;i<11;++i) varyings[i]=outputs[i+1];
    varyings[11]=vec4(gl_Position.z);
}
