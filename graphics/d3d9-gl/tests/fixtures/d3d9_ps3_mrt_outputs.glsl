#version 430 core
layout(location = 2) uniform float d9_alpha_test_enable;
layout(location = 3) uniform float d9_alpha_test_func;
layout(location = 4) uniform float d9_alpha_test_ref;
struct VSP {
    vec4 halfpix;
    vec4 ascale[16];
};
struct PSP {
    float alpha_ref;
    int alpha_func;
    int fog_mode;
    int pad0_;
    vec4 fog_color;
    float fog_start;
    float fog_end;
    float fog_density;
    float pad1_;
    vec4 lod_bias[4];
};
struct V2F {
    vec4 pos;
    vec4 d0_;
    vec4 d1_;
    vec4 t0_;
    vec4 t1_;
    vec4 t2_;
    vec4 t3_;
    vec4 t4_;
    vec4 t5_;
    vec4 t6_;
    vec4 t7_;
    float fog;
    float fogz;
};
struct PSOut {
    vec4 color0_;
    vec4 color1_;
    vec4 color2_;
    vec4 color3_;
};
layout(std140, binding = 4) uniform type_7_block_0Fragment { vec4 _group_0_binding_2_fs[4]; };

layout(location = 0) smooth in vec4 _vs2fs_location0;
layout(location = 1) smooth in vec4 _vs2fs_location1;
layout(location = 2) smooth in vec4 _vs2fs_location2;
layout(location = 3) smooth in vec4 _vs2fs_location3;
layout(location = 4) smooth in vec4 _vs2fs_location4;
layout(location = 5) smooth in vec4 _vs2fs_location5;
layout(location = 6) smooth in vec4 _vs2fs_location6;
layout(location = 7) smooth in vec4 _vs2fs_location7;
layout(location = 8) smooth in vec4 _vs2fs_location8;
layout(location = 9) smooth in vec4 _vs2fs_location9;
layout(location = 10) smooth in float _vs2fs_location10;
layout(location = 11) smooth in float _vs2fs_location11;
layout(location = 0) out vec4 _fs2p_location0;
layout(location = 1) out vec4 _fs2p_location1;
layout(location = 2) out vec4 _fs2p_location2;
layout(location = 3) out vec4 _fs2p_location3;

vec4 d9_dz(vec4 v) {
    return vec4((v.x / v.z), (v.y / v.z), v.z, v.w);
}

vec4 d9_dw(vec4 v_1) {
    return vec4((v_1.x / v_1.w), (v_1.y / v_1.w), v_1.z, v_1.w);
}

vec4 d9_lit(vec4 a) {
    vec4 o = vec4(0.0);
    bool local = false;
    o = vec4(1.0, max(a.x, 0.0), 0.0, 1.0);
    if ((a.x > 0.0)) {
        local = (a.y > 0.0);
    } else {
        local = false;
    }
    bool _e18 = local;
    if (_e18) {
        o.z = pow(a.y, clamp(a.w, -127.9961, 127.9961));
    }
    vec4 _e26 = o;
    return _e26;
}

vec4 d9_round(vec4 v_2) {
    return (sign(v_2) * floor((abs(v_2) + vec4(0.5))));
}

vec4 d9_alpha(vec4 v_3) {
    return vec4(0.0, 0.0, 0.0, v_3.x);
}

vec4 d9_shadow(sampler2DShadow t_1, vec4 c) {
    float r_1 = textureLod(t_1, vec3(c.xy, clamp(c.z, 0.0, 1.0)), 0.0);
    return vec4(r_1, r_1, r_1, 1.0);
}

vec4 d9_nrm(vec4 a_1) {
    float l = length(a_1.xyz);
    if ((l > 0.0)) {
        return (a_1 / vec4(l));
    }
    return vec4(0.0);
}

bool d9_alpha_test_failed(float alpha) {
    if (d9_alpha_test_enable <= 0.5) return false;
    float a = floor(clamp(alpha, 0.0, 1.0) * 255.0 + 0.5);
    float r = d9_alpha_test_ref;
    if (d9_alpha_test_func == 1.0) return true;
    if (d9_alpha_test_func == 2.0) return a >= r;
    if (d9_alpha_test_func == 3.0) return a != r;
    if (d9_alpha_test_func == 4.0) return a > r;
    if (d9_alpha_test_func == 5.0) return a <= r;
    if (d9_alpha_test_func == 6.0) return a == r;
    if (d9_alpha_test_func == 7.0) return a < r;
    return false;
}

void main() {
    V2F vin = V2F(gl_FragCoord, _vs2fs_location0, _vs2fs_location1, _vs2fs_location2, _vs2fs_location3, _vs2fs_location4, _vs2fs_location5, _vs2fs_location6, _vs2fs_location7, _vs2fs_location8, _vs2fs_location9, _vs2fs_location10, _vs2fs_location11);
    vec4 r[32] = vec4[32](vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0));
    vec4 tc[8] = vec4[8](vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0));
    vec4 t[8] = vec4[8](vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0));
    vec4 iv[16] = vec4[16](vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0));
    vec4 oc[4] = vec4[4](vec4(0.0), vec4(0.0), vec4(0.0), vec4(0.0));
    tc = vec4[8](vin.t0_, vin.t1_, vin.t2_, vin.t3_, vin.t4_, vin.t5_, vin.t6_, vin.t7_);
    vec4 _e11[8] = tc;
    t = _e11;
    oc[0].w = 1.0;
    vec4 _e20 = _group_0_binding_2_fs[0];
    oc[0] = _e20.xyzw;
    vec4 _e25 = _group_0_binding_2_fs[1];
    oc[1] = _e25.xyzw;
    vec4 _e30 = _group_0_binding_2_fs[2];
    oc[2] = _e30.xyzw;
    vec4 _e35 = _group_0_binding_2_fs[3];
    oc[3] = _e35.xyzw;
    vec4 _e38 = oc[0];
    vec4 _e40 = oc[1];
    vec4 _e42 = oc[2];
    vec4 _e44 = oc[3];
    PSOut _tmp_return = PSOut(_e38, _e40, _e42, _e44);
    _fs2p_location0 = _tmp_return.color0_;
    _fs2p_location1 = _tmp_return.color1_;
    _fs2p_location2 = _tmp_return.color2_;
    _fs2p_location3 = _tmp_return.color3_;
    if (d9_alpha_test_failed(_fs2p_location0.a)) discard;
    return;
}
