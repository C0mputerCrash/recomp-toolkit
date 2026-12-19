#version 460
layout(location=0) in vec4 attributes[16];
layout(location=0) out vec4 varyings[12];

vec4 readAttribute(int index) {
    vec4 value=attributes[index];
    if((uint(params[7].w)&(1u<<uint(index)))!=0u) value.w=1.0;
    return value;
}

vec4 readSource(int index) {
    return index<16?readAttribute(index):fc[index-16];
}

void main() {
    vec4 p=readSource(ic[0].y);
    vec4 pos=p;
    if(ic[0].x==2) {
        pos=vec4(dot(p,fc[ic[1].x]),dot(p,fc[ic[1].y]),
                 dot(p,fc[ic[1].z]),dot(p,fc[ic[1].w]));
    }
    gl_Position=pos;
    gl_Position.xy+=params[0].xy*gl_Position.w;
    for(int i=0;i<11;++i) {
        int src=uniformComponent(ic[2+(i>>2)],i&3);
        varyings[i]=src>=0?readSource(src):(i==10?vec4(1.0,0.0,0.0,0.0):vec4(0.0));
    }
    varyings[11]=vec4(pos.z);
}
