// d3dx9.cpp - the D3DX 9 maths and the effect loader. The game uses the maths for its
// own culling and placement, so every function computes what the SDK documents. Effects
// are read from the executable's resources; the effect and pool objects are the Rust-backed
// ones in d3d9.cpp.
#include "com.h"
#include "dx.h"
#include "d3dx9tex.h"
#include "d3dx9shader_shim.h"
#include "d3dx9effect_shim.h"
#include "../runtime/guest.h"
#include "../runtime/memory.h"

#include <string.h>
#include <math.h>
#include <cctype>
#include <iterator>
#include <algorithm>
#include <string>

void X_D3DXDebugMute(X86 *c) {
    static uint32_t mute = 0;
    uint32_t previous = mute;
    mute = arg(c, 0);
    set_eax(c, previous);
}

// ---------------------------------------------------------------------------
// Guest floats
// ---------------------------------------------------------------------------
static float rf(uint32_t a) {
    uint32_t bits = rd32(a);
    float f;
    memcpy(&f, &bits, 4);
    return f;
}
static void wf(uint32_t a, float v) {
    uint32_t bits;
    memcpy(&bits, &v, 4);
    wr32(a, bits);
}
static void read_matrix(uint32_t p, float m[16]) {
    for (int i = 0; i < 16; ++i)
        m[i] = rf(p + 4u * (uint32_t)i);
}
static void write_matrix(uint32_t p, const float m[16]) {
    for (int i = 0; i < 16; ++i)
        wf(p + 4u * (uint32_t)i, m[i]);
}

void X_D3DXCheckVersion(X86 *c) {
    uint32_t d3d = arg(c, 0), d3dx = arg(c, 1);
    if (d3d != 32 || d3dx < 26)
        LOGW("d3dx9: D3DXCheckVersion(D3D %u, D3DX %u): unsupported SDK version", d3d, d3dx);
    set_eax(c, d3d == 32 && d3dx >= 26 ? 1 : 0);
}

void X_D3DXMatrixTranslation(X86 *c) {
    uint32_t out = arg(c, 0);
    float m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    uint32_t xb = arg(c, 1), yb = arg(c, 2), zb = arg(c, 3);
    memcpy(&m[12], &xb, 4);
    memcpy(&m[13], &yb, 4);
    memcpy(&m[14], &zb, 4);
    write_matrix(out, m);
    set_eax(c, out);
}

// Left-handed projections, exactly as the SDK builds them. The float
// arguments arrive as dwords on the stack.
static float argf(X86 *c, int n) {
    uint32_t bits = arg(c, (uint32_t)n);
    float f;
    memcpy(&f, &bits, 4);
    return f;
}

void X_D3DXMatrixOrthoLH(X86 *c) {
    uint32_t out = arg(c, 0);
    float w = argf(c, 1), h = argf(c, 2), zn = argf(c, 3), zf = argf(c, 4);
    float m[16] = {0};
    m[0] = 2.0f / w;
    m[5] = 2.0f / h;
    m[10] = 1.0f / (zf - zn);
    m[14] = zn / (zn - zf);
    m[15] = 1.0f;
    write_matrix(out, m);
    set_eax(c, out);
}

void X_D3DXMatrixPerspectiveLH(X86 *c) {
    uint32_t out = arg(c, 0);
    float w = argf(c, 1), h = argf(c, 2), zn = argf(c, 3), zf = argf(c, 4);
    float m[16] = {0};
    m[0] = 2.0f * zn / w;
    m[5] = 2.0f * zn / h;
    m[10] = zf / (zf - zn);
    m[11] = 1.0f;
    m[14] = -zn * zf / (zf - zn);
    write_matrix(out, m);
    set_eax(c, out);
}

// Vectors. Transform takes a 3-vector to a 4-vector; TransformCoord divides
// through by w; TransformNormal ignores translation.
void X_D3DXVec4Transform(X86 *c) {
    uint32_t out = arg(c, 0), v = arg(c, 1), pm = arg(c, 2);
    float m[16], in[4], r[4];
    read_matrix(pm, m);
    for (int i = 0; i < 4; ++i)
        in[i] = rf(v + 4u * (uint32_t)i);
    for (int j = 0; j < 4; ++j)
        r[j] = in[0] * m[j] + in[1] * m[4 + j] + in[2] * m[8 + j] + in[3] * m[12 + j];
    for (int i = 0; i < 4; ++i)
        wf(out + 4u * (uint32_t)i, r[i]);
    set_eax(c, out);
}

void X_D3DXVec3Transform(X86 *c) {
    uint32_t out = arg(c, 0), v = arg(c, 1), pm = arg(c, 2);
    float m[16], x = rf(v), y = rf(v + 4), z = rf(v + 8);
    read_matrix(pm, m);
    for (int j = 0; j < 4; ++j)
        wf(out + 4u * (uint32_t)j, x * m[j] + y * m[4 + j] + z * m[8 + j] + m[12 + j]);
    set_eax(c, out);
}

void X_D3DXVec3TransformNormal(X86 *c) {
    uint32_t out = arg(c, 0), v = arg(c, 1), pm = arg(c, 2);
    float m[16], x = rf(v), y = rf(v + 4), z = rf(v + 8);
    read_matrix(pm, m);
    for (int j = 0; j < 3; ++j)
        wf(out + 4u * (uint32_t)j, x * m[j] + y * m[4 + j] + z * m[8 + j]);
    set_eax(c, out);
}

void X_D3DXVec3TransformCoordArray(X86 *c) {
    uint32_t out = arg(c, 0), out_stride = arg(c, 1), in = arg(c, 2), in_stride = arg(c, 3);
    uint32_t pm = arg(c, 4), n = arg(c, 5);
    float m[16];
    read_matrix(pm, m);
    for (uint32_t k = 0; k < n; ++k) {
        uint32_t s = in + k * in_stride, d = out + k * out_stride;
        float x = rf(s), y = rf(s + 4), z = rf(s + 8);
        float r[4];
        for (int j = 0; j < 4; ++j)
            r[j] = x * m[j] + y * m[4 + j] + z * m[8 + j] + m[12 + j];
        float w = r[3] == 0.0f ? 1.0f : 1.0f / r[3];
        wf(d, r[0] * w);
        wf(d + 4, r[1] * w);
        wf(d + 8, r[2] * w);
    }
    set_eax(c, out);
}

void X_D3DXVec3Normalize(X86 *c) {
    uint32_t out = arg(c, 0), v = arg(c, 1);
    float x = rf(v), y = rf(v + 4), z = rf(v + 8);
    float len = sqrtf(x * x + y * y + z * z);
    float s = len > 0.0f ? 1.0f / len : 0.0f;
    wf(out, x * s);
    wf(out + 4, y * s);
    wf(out + 8, z * s);
    set_eax(c, out);
}

// Row-major 4x4 composition, matching the Direct3D vector-on-the-left order
// (v' = v * M). Composing A then B yields A * B.
static void m44_mul(float *out, const float *a, const float *b) {
    float t[16];
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            t[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j] +
                           a[i * 4 + 3] * b[12 + j];
    memcpy(out, t, sizeof t);
}
static void m44_identity(float *m) {
    float id[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    memcpy(m, id, sizeof id);
}
static void m44_translation(float *m, float x, float y, float z) {
    m44_identity(m);
    m[12] = x;
    m[13] = y;
    m[14] = z;
}
static void m44_scaling(float *m, float x, float y, float z) {
    memset(m, 0, 64);
    m[0] = x;
    m[5] = y;
    m[10] = z;
    m[15] = 1.0f;
}
static void m44_rot_quat(float *m, float qx, float qy, float qz, float qw) {
    float nq = qx * qx + qy * qy + qz * qz + qw * qw;
    float s = nq > 0.0f ? 2.0f / nq : 0.0f;
    float xs = qx * s, ys = qy * s, zs = qz * s;
    float wx = qw * xs, wy = qw * ys, wz = qw * zs;
    float xx = qx * xs, xy = qx * ys, xz = qx * zs;
    float yy = qy * ys, yz = qy * zs, zz = qz * zs;
    m[0] = 1.0f - (yy + zz);
    m[1] = xy - wz;
    m[2] = xz + wy;
    m[3] = 0.0f;
    m[4] = xy + wz;
    m[5] = 1.0f - (xx + zz);
    m[6] = yz - wx;
    m[7] = 0.0f;
    m[8] = xz - wy;
    m[9] = yz + wx;
    m[10] = 1.0f - (xx + yy);
    m[11] = 0.0f;
    m[12] = m[13] = m[14] = 0.0f;
    m[15] = 1.0f;
}
static bool m44_inverse(float *out, const float *m) {
    float a[4][8];
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j)
            a[i][j] = m[i * 4 + j];
        for (int j = 4; j < 8; ++j)
            a[i][j] = (i == j - 4) ? 1.0f : 0.0f;
    }
    for (int col = 0; col < 4; ++col) {
        int pivot = col;
        for (int r = col + 1; r < 4; ++r)
            if (fabsf(a[r][col]) > fabsf(a[pivot][col]))
                pivot = r;
        if (fabsf(a[pivot][col]) < 1e-20f)
            return false;
        if (pivot != col)
            for (int j = 0; j < 8; ++j) {
                float t = a[col][j];
                a[col][j] = a[pivot][j];
                a[pivot][j] = t;
            }
        float d = a[col][col];
        for (int j = 0; j < 8; ++j)
            a[col][j] /= d;
        for (int r = 0; r < 4; ++r) {
            if (r == col)
                continue;
            float f = a[r][col];
            if (f != 0.0f)
                for (int j = 0; j < 8; ++j)
                    a[r][j] -= f * a[col][j];
        }
    }
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j)
            out[i * 4 + j] = a[i][j + 4];
    return true;
}
static void read_vec3(uint32_t p, float *x, float *y, float *z) {
    *x = rf(p);
    *y = rf(p + 4);
    *z = rf(p + 8);
}
static void read_quat(uint32_t p, float *x, float *y, float *z, float *w) {
    *x = rf(p);
    *y = rf(p + 4);
    *z = rf(p + 8);
    *w = rf(p + 12);
}

void X_D3DXMatrixRotationY(X86 *c) {
    uint32_t out = arg(c, 0);
    float a = argf(c, 1), s = sinf(a), co = cosf(a);
    float m[16] = {0};
    m[0] = co;
    m[2] = -s;
    m[5] = 1.0f;
    m[8] = s;
    m[10] = co;
    m[15] = 1.0f;
    write_matrix(out, m);
    set_eax(c, out);
}

void X_D3DXMatrixRotationZ(X86 *c) {
    uint32_t out = arg(c, 0);
    float a = argf(c, 1), s = sinf(a), co = cosf(a);
    float m[16] = {0};
    m[0] = co;
    m[1] = s;
    m[4] = -s;
    m[5] = co;
    m[10] = 1.0f;
    m[15] = 1.0f;
    write_matrix(out, m);
    set_eax(c, out);
}

void X_D3DXMatrixRotationAxis(X86 *c) {
    uint32_t out = arg(c, 0), v = arg(c, 1);
    float angle = argf(c, 2);
    float x, y, z;
    read_vec3(v, &x, &y, &z);
    float len = sqrtf(x * x + y * y + z * z);
    if (len > 0.0f) {
        x /= len;
        y /= len;
        z /= len;
    } else {
        x = 1.0f;
        y = z = 0.0f;
    }
    float s = sinf(angle), co = cosf(angle), cc = 1.0f - co;
    float m[16];
    m[0] = x * x * cc + co;
    m[1] = x * y * cc + z * s;
    m[2] = x * z * cc - y * s;
    m[3] = 0.0f;
    m[4] = x * y * cc - z * s;
    m[5] = y * y * cc + co;
    m[6] = y * z * cc + x * s;
    m[7] = 0.0f;
    m[8] = x * z * cc + y * s;
    m[9] = y * z * cc - x * s;
    m[10] = z * z * cc + co;
    m[11] = 0.0f;
    m[12] = m[13] = m[14] = 0.0f;
    m[15] = 1.0f;
    write_matrix(out, m);
    set_eax(c, out);
}

void X_D3DXMatrixRotationYawPitchRoll(X86 *c) {
    uint32_t out = arg(c, 0);
    float yaw = argf(c, 1), pitch = argf(c, 2), roll = argf(c, 3);
    float sy = sinf(yaw), cy = cosf(yaw);
    float sp = sinf(pitch), cp = cosf(pitch);
    float sr = sinf(roll), cr = cosf(roll);
    float m[16];
    m[0] = sr * sp * sy + cr * cy;
    m[1] = sr * cp;
    m[2] = sr * sp * cy - cr * sy;
    m[3] = 0.0f;
    m[4] = cr * sp * sy - sr * cy;
    m[5] = cr * cp;
    m[6] = cr * sp * cy + sr * sy;
    m[7] = 0.0f;
    m[8] = cp * sy;
    m[9] = -sp;
    m[10] = cp * cy;
    m[11] = 0.0f;
    m[12] = m[13] = m[14] = 0.0f;
    m[15] = 1.0f;
    write_matrix(out, m);
    set_eax(c, out);
}

void X_D3DXMatrixRotationQuaternion(X86 *c) {
    uint32_t out = arg(c, 0), q = arg(c, 1);
    float qx, qy, qz, qw;
    read_quat(q, &qx, &qy, &qz, &qw);
    float m[16];
    m44_rot_quat(m, qx, qy, qz, qw);
    write_matrix(out, m);
    set_eax(c, out);
}

void X_D3DXMatrixTransformation(X86 *c) {
    uint32_t out = arg(c, 0);
    uint32_t sc = arg(c, 1), sr = arg(c, 2), s = arg(c, 3);
    uint32_t rc = arg(c, 4), r = arg(c, 5), t = arg(c, 6);
    float sx = 1, sy = 1, sz = 1;
    if (s)
        read_vec3(s, &sx, &sy, &sz);
    float srx = 0, sry = 0, srz = 0, srw = 1;
    if (sr)
        read_quat(sr, &srx, &sry, &srz, &srw);
    float scx = 0, scy = 0, scz = 0;
    if (sc)
        read_vec3(sc, &scx, &scy, &scz);
    float rcx = 0, rcy = 0, rcz = 0;
    if (rc)
        read_vec3(rc, &rcx, &rcy, &rcz);
    float rx = 0, ry = 0, rz = 0, rw = 1;
    if (r)
        read_quat(r, &rx, &ry, &rz, &rw);
    float tx = 0, ty = 0, tz = 0;
    if (t)
        read_vec3(t, &tx, &ty, &tz);

    float tnsc[16], srm[16], sm[16], tsc[16], tnrc[16], rm[16], trc[16], tm[16];
    m44_translation(tnsc, -scx, -scy, -scz);
    m44_rot_quat(srm, srx, sry, srz, srw);
    m44_scaling(sm, sx, sy, sz);
    m44_translation(tsc, scx, scy, scz);
    m44_translation(tnrc, -rcx, -rcy, -rcz);
    m44_rot_quat(rm, rx, ry, rz, rw);
    m44_translation(trc, rcx, rcy, rcz);
    m44_translation(tm, tx, ty, tz);

    float m1[16], m2[16], m3[16];
    m44_mul(m1, tnsc, srm);
    m44_mul(m2, m1, sm);
    m44_mul(m1, m2, tsc);
    m44_mul(m2, tnrc, rm);
    m44_mul(m3, m2, trc);
    m44_mul(m2, m3, tm);
    m44_mul(m3, m1, m2);
    write_matrix(out, m3);
    set_eax(c, out);
}

void X_D3DXMatrixAffineTransformation(X86 *c) {
    uint32_t out = arg(c, 0);
    uint32_t s = arg(c, 1), rc = arg(c, 2), r = arg(c, 3), t = arg(c, 4);
    float sx = 1, sy = 1, sz = 1;
    if (s)
        read_vec3(s, &sx, &sy, &sz);
    float rcx = 0, rcy = 0, rcz = 0;
    if (rc)
        read_vec3(rc, &rcx, &rcy, &rcz);
    float rx = 0, ry = 0, rz = 0, rw = 1;
    if (r)
        read_quat(r, &rx, &ry, &rz, &rw);
    float tx = 0, ty = 0, tz = 0;
    if (t)
        read_vec3(t, &tx, &ty, &tz);

    float sm[16], tnrc[16], rm[16], trc[16], tm[16], m1[16], m2[16];
    m44_scaling(sm, sx, sy, sz);
    m44_translation(tnrc, -rcx, -rcy, -rcz);
    m44_rot_quat(rm, rx, ry, rz, rw);
    m44_translation(trc, rcx, rcy, rcz);
    m44_translation(tm, tx, ty, tz);
    m44_mul(m1, sm, tnrc);
    m44_mul(m2, m1, rm);
    m44_mul(m1, m2, trc);
    m44_mul(m2, m1, tm);
    write_matrix(out, m2);
    set_eax(c, out);
}

void X_D3DXQuaternionMultiply(X86 *c) {
    uint32_t out = arg(c, 0), q1 = arg(c, 1), q2 = arg(c, 2);
    float px, py, pz, pw, qx, qy, qz, qw;
    read_quat(q1, &px, &py, &pz, &pw);
    read_quat(q2, &qx, &qy, &qz, &qw);
    wf(out, qw * px + qx * pw + qy * pz - qz * py);
    wf(out + 4, qw * py + qy * pw + qz * px - qx * pz);
    wf(out + 8, qw * pz + qz * pw + qx * py - qy * px);
    wf(out + 12, qw * pw - qx * px - qy * py - qz * pz);
    set_eax(c, out);
}

void X_D3DXQuaternionRotationAxis(X86 *c) {
    uint32_t out = arg(c, 0), v = arg(c, 1);
    float angle = argf(c, 2);
    float x, y, z;
    read_vec3(v, &x, &y, &z);
    float len = sqrtf(x * x + y * y + z * z);
    if (len > 0.0f) {
        x /= len;
        y /= len;
        z /= len;
    } else {
        x = 1.0f;
        y = z = 0.0f;
    }
    float s = sinf(angle * 0.5f);
    wf(out, x * s);
    wf(out + 4, y * s);
    wf(out + 8, z * s);
    wf(out + 12, cosf(angle * 0.5f));
    set_eax(c, out);
}

void X_D3DXQuaternionRotationMatrix(X86 *c) {
    uint32_t out = arg(c, 0), p = arg(c, 1);
    float m[16];
    read_matrix(p, m);
    float q[4];
    float tr = m[0] + m[5] + m[10];
    if (tr > 0.0f) {
        float s = sqrtf(tr + 1.0f);
        q[3] = s * 0.5f;
        s = 0.5f / s;
        q[0] = (m[9] - m[6]) * s;
        q[1] = (m[2] - m[8]) * s;
        q[2] = (m[4] - m[1]) * s;
    } else {
        int i = m[0] > m[5] ? 0 : 1;
        if (m[10] > m[i * 4 + i])
            i = 2;
        int j = (i + 1) % 3, k = (i + 2) % 3;
        float s = sqrtf(m[i * 4 + i] - m[j * 4 + j] - m[k * 4 + k] + 1.0f);
        q[i] = s * 0.5f;
        if (s != 0.0f)
            s = 0.5f / s;
        q[3] = (m[k * 4 + j] - m[j * 4 + k]) * s;
        q[j] = (m[j * 4 + i] + m[i * 4 + j]) * s;
        q[k] = (m[i * 4 + k] + m[k * 4 + i]) * s;
    }
    wf(out, q[0]);
    wf(out + 4, q[1]);
    wf(out + 8, q[2]);
    wf(out + 12, q[3]);
    set_eax(c, out);
}

void X_D3DXQuaternionRotationYawPitchRoll(X86 *c) {
    uint32_t out = arg(c, 0);
    float yaw = argf(c, 1), pitch = argf(c, 2), roll = argf(c, 3);
    float sy = sinf(yaw * 0.5f), cy = cosf(yaw * 0.5f);
    float sp = sinf(pitch * 0.5f), cp = cosf(pitch * 0.5f);
    float sr = sinf(roll * 0.5f), cr = cosf(roll * 0.5f);
    wf(out, sy * cp * sr + cy * sp * cr);
    wf(out + 4, sy * cp * cr - cy * sp * sr);
    wf(out + 8, cy * cp * sr - sy * sp * cr);
    wf(out + 12, cy * cp * cr + sy * sp * sr);
    set_eax(c, out);
}

void X_D3DXVec2Normalize(X86 *c) {
    uint32_t out = arg(c, 0), v = arg(c, 1);
    float x = rf(v), y = rf(v + 4);
    float len = sqrtf(x * x + y * y);
    float s = len > 0.0f ? 1.0f / len : 0.0f;
    wf(out, x * s);
    wf(out + 4, y * s);
    set_eax(c, out);
}

void X_D3DXPlaneFromPoints(X86 *c) {
    uint32_t out = arg(c, 0), p1 = arg(c, 1), p2 = arg(c, 2), p3 = arg(c, 3);
    float x1, y1, z1, x2, y2, z2, x3, y3, z3;
    read_vec3(p1, &x1, &y1, &z1);
    read_vec3(p2, &x2, &y2, &z2);
    read_vec3(p3, &x3, &y3, &z3);
    float e1x = x2 - x1, e1y = y2 - y1, e1z = z2 - z1;
    float e2x = x3 - x1, e2y = y3 - y1, e2z = z3 - z1;
    float nx = e1y * e2z - e1z * e2y;
    float ny = e1z * e2x - e1x * e2z;
    float nz = e1x * e2y - e1y * e2x;
    wf(out, nx);
    wf(out + 4, ny);
    wf(out + 8, nz);
    wf(out + 12, -(nx * x1 + ny * y1 + nz * z1));
    set_eax(c, out);
}

void X_D3DXPlaneNormalize(X86 *c) {
    uint32_t out = arg(c, 0), p = arg(c, 1);
    float a = rf(p), b = rf(p + 4), pc = rf(p + 8), d = rf(p + 12);
    float len = sqrtf(a * a + b * b + pc * pc);
    if (len > 0.0f) {
        a /= len;
        b /= len;
        pc /= len;
        d /= len;
    }
    wf(out, a);
    wf(out + 4, b);
    wf(out + 8, pc);
    wf(out + 12, d);
    uint32_t bits;
    memcpy(&bits, &len, 4);
    set_eax(c, bits);
}

void X_D3DXVec3Project(X86 *c) {
    uint32_t out = arg(c, 0), v = arg(c, 1), vp = arg(c, 2);
    uint32_t proj = arg(c, 3), view = arg(c, 4), world = arg(c, 5);
    float worldm[16], viewm[16], projm[16], m[16];
    if (world)
        read_matrix(world, worldm);
    else
        m44_identity(worldm);
    if (view)
        read_matrix(view, viewm);
    else
        m44_identity(viewm);
    if (proj)
        read_matrix(proj, projm);
    else
        m44_identity(projm);
    m44_mul(m, worldm, viewm);
    m44_mul(m, m, projm);
    float x, y, z;
    read_vec3(v, &x, &y, &z);
    float cx = x * m[0] + y * m[4] + z * m[8] + m[12];
    float cy = x * m[1] + y * m[5] + z * m[9] + m[13];
    float cz = x * m[2] + y * m[6] + z * m[10] + m[14];
    float cw = x * m[3] + y * m[7] + z * m[11] + m[15];
    if (cw != 0.0f) {
        cx /= cw;
        cy /= cw;
        cz /= cw;
    }
    float vpx = (float)rd32(vp), vpy = (float)rd32(vp + 4);
    float vpw = (float)rd32(vp + 8), vph = (float)rd32(vp + 12);
    float minz = rf(vp + 16), maxz = rf(vp + 20);
    wf(out, vpx + (1.0f + cx) * vpw / 2);
    wf(out + 4, vpy + (1.0f - cy) * vph / 2);
    wf(out + 8, minz + cz * (maxz - minz));
    set_eax(c, out);
}

void X_D3DXVec3Unproject(X86 *c) {
    uint32_t out = arg(c, 0), v = arg(c, 1), vp = arg(c, 2);
    uint32_t proj = arg(c, 3), view = arg(c, 4), world = arg(c, 5);
    float worldm[16], viewm[16], projm[16], m[16], inv[16];
    if (world)
        read_matrix(world, worldm);
    else
        m44_identity(worldm);
    if (view)
        read_matrix(view, viewm);
    else
        m44_identity(viewm);
    if (proj)
        read_matrix(proj, projm);
    else
        m44_identity(projm);
    m44_mul(m, worldm, viewm);
    m44_mul(m, m, projm);
    if (!m44_inverse(inv, m))
        m44_identity(inv);
    float vpx = (float)rd32(vp), vpy = (float)rd32(vp + 4);
    float vpw = (float)rd32(vp + 8), vph = (float)rd32(vp + 12);
    float minz = rf(vp + 16), maxz = rf(vp + 20);
    float x = rf(v), y = rf(v + 4), z = rf(v + 8);
    float cx = (x - vpx) * 2.0f / vpw - 1.0f;
    float cy = 1.0f - (y - vpy) * 2.0f / vph;
    float cz = (z - minz) / (maxz - minz);
    float wx = cx * inv[0] + cy * inv[4] + cz * inv[8] + inv[12];
    float wy = cx * inv[1] + cy * inv[5] + cz * inv[9] + inv[13];
    float wz = cx * inv[2] + cy * inv[6] + cz * inv[10] + inv[14];
    float ww = cx * inv[3] + cy * inv[7] + cz * inv[11] + inv[15];
    if (ww != 0.0f) {
        wx /= ww;
        wy /= ww;
        wz /= ww;
    }
    wf(out, wx);
    wf(out + 4, wy);
    wf(out + 8, wz);
    set_eax(c, out);
}

static const uint32_t D3DERR_INVALIDCALLX = 0x8876086cu;

// ---- The effect's resource, read from the module the game named -----------
static bool name_matches(uint32_t entry_name, const std::string &want) {
    uint16_t len = (uint16_t)(gm_ptr(entry_name)[0] | gm_ptr(entry_name)[1] << 8);
    if (len != want.size())
        return false;
    for (uint16_t i = 0; i < len; ++i) {
        uint16_t ch = (uint16_t)(gm_ptr(entry_name + 2 + 2u * i)[0] |
                                 gm_ptr(entry_name + 2 + 2u * i)[1] << 8);
        if (ch > 0x7f || std::toupper(ch) != std::toupper((unsigned char)want[i]))
            return false;
    }
    return true;
}

// Walks the module's resource directory for RT_RCDATA with the given name or
// number; the loader maps the headers and every section, so this is all guest
// memory.
static bool find_rcdata(uint32_t module, uint32_t name_arg, uint32_t *addr, uint32_t *size) {
    if (!module || !gm_fits(module, 0x40) || rd32(module) % 65536 != 0x5a4d)
        return false;
    uint32_t pe = module + rd32(module + 0x3c);
    if (!gm_fits(pe, 0xa0) || rd32(pe) != 0x4550)
        return false;
    uint32_t root = module + rd32(pe + 0x18 + 0x60 + 2 * 8);
    std::string want;
    uint32_t want_id = 0;
    if (name_arg > 0xffff)
        want = gm_str(name_arg, 256);
    else
        want_id = name_arg;
    auto find = [&](uint32_t dir, bool by_type, uint32_t type) -> uint32_t {
        uint16_t named = (uint16_t)(rd32(dir + 12) & 0xffff),
                 ids = (uint16_t)(rd32(dir + 12) >> 16);
        for (uint32_t i = 0; i < (uint32_t)named + ids; ++i) {
            uint32_t e = dir + 16 + 8 * i, nm = rd32(e), off = rd32(e + 4);
            bool hit;
            if (by_type)
                hit = !(nm & 0x80000000u) && nm == type;
            else if (!want.empty())
                hit = (nm & 0x80000000u) && name_matches(root + (nm & 0x7fffffffu), want);
            else
                hit = !(nm & 0x80000000u) && nm == want_id;
            if (hit)
                return off;
        }
        return 0;
    };
    uint32_t type_off = find(root, true, 10); // RT_RCDATA
    if (!(type_off & 0x80000000u))
        return false;
    uint32_t name_off = find(root + (type_off & 0x7fffffffu), false, 0);
    if (!(name_off & 0x80000000u))
        return false;
    uint32_t lang_dir = root + (name_off & 0x7fffffffu);
    uint32_t data_entry = root + (rd32(lang_dir + 16 + 4) & 0x7fffffffu);
    *addr = module + rd32(data_entry);
    *size = rd32(data_entry + 4);
    return gm_fits(*addr, *size);
}

// (pDevice, pSrcData, SrcDataLen, pDefines, pInclude, Flags, pPool, ppEffect,
//  ppCompilationErrors)
void X_D3DXCreateEffect(X86 *c) {
    uint32_t device = arg(c, 0), src = arg(c, 1), size = arg(c, 2);
    uint32_t flags = arg(c, 5), pool = arg(c, 6), out = arg(c, 7), errors = arg(c, 8);
    if (errors && gm_valid(errors, 4))
        wr32(errors, 0);
    if (!out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALLX);
        return;
    }
    wr32(out, 0);
    ComObj *dev = com_this(device);
    if (!dev || dev->kind != K_D3D9DEVICE || !dev->d3d9_device || !src || !gm_valid(src, size)) {
        com_ret(c, D3DERR_INVALIDCALLX);
        return;
    }
    efx_create(c, dev, pool, flags, out, (const uint8_t *)gm_ptr(src), size);
}

// (pDevice, hSrcModule, pSrcResource, pDefines, pInclude, Flags, pPool,
//  ppEffect, ppCompilationErrors)
void X_D3DXCreateEffectFromResourceA(X86 *c) {
    uint32_t device = arg(c, 0), module = arg(c, 1), resource = arg(c, 2);
    uint32_t flags = arg(c, 5), pool = arg(c, 6), out = arg(c, 7), errors = arg(c, 8);
    if (errors && gm_valid(errors, 4))
        wr32(errors, 0);
    if (!out || !gm_valid(out, 4)) {
        com_ret(c, D3DERR_INVALIDCALLX);
        return;
    }
    wr32(out, 0);
    ComObj *dev = com_this(device);
    if (!dev || dev->kind != K_D3D9DEVICE || !dev->d3d9_device) {
        com_ret(c, D3DERR_INVALIDCALLX);
        return;
    }
    if (!module)
        module = IMAGE_BASE;
    uint32_t addr = 0, size = 0;
    if (!find_rcdata(module, resource, &addr, &size)) {
        LOGW("d3dx9: effect resource %08x: no RCDATA resource of that name in module %08x",
             resource, module);
        com_ret(c, D3DERR_INVALIDCALLX);
        return;
    }
    efx_create(c, dev, pool, flags, out, (const uint8_t *)gm_ptr(addr), size);
}

static const ImportShim g_d3dx9_27_exports[] = {
    {"d3dx9_27.dll", "D3DXCheckVersion", 2, X_D3DXCheckVersion},
    {"d3dx9_27.dll", "D3DXCompileShader", 10, X_D3DXCompileShader},
    {"d3dx9_27.dll", "D3DXGetPixelShaderProfile", 1, X_D3DXGetPixelShaderProfile},
    {"d3dx9_27.dll", "D3DXGetVertexShaderProfile", 1, X_D3DXGetVertexShaderProfile},
    {"d3dx9_27.dll", "D3DXMatrixMultiply", 3, X_D3DX33MatrixMultiply},
    {"d3dx9_27.dll", "D3DXMatrixMultiplyTranspose", 3, X_D3DXMatrixMultiplyTranspose},
    {"d3dx9_27.dll", "D3DXMatrixTranspose", 2, X_D3DX33MatrixTranspose},
    {"d3dx9_27.dll", "D3DXVec3Transform", 3, X_D3DXVec3Transform},
    {"d3dx9_27.dll", "D3DXVec3TransformNormal", 3, X_D3DXVec3TransformNormal},
};

static const ImportShim g_d3dx9_exports[] = {
    {"d3dx9_26.dll", "D3DXCreateEffectPool", 1, X_D3DX33CreateEffectPool},
    {"d3dx9_26.dll", "D3DXCreateEffectFromResourceA", 9, X_D3DXCreateEffectFromResourceA},
    {"d3dx9_26.dll", "D3DXMatrixMultiply", 3, X_D3DX33MatrixMultiply},
    {"d3dx9_26.dll", "D3DXMatrixInverse", 3, X_D3DXMatrixInverse},
    {"d3dx9_26.dll", "D3DXMatrixTranspose", 2, X_D3DX33MatrixTranspose},
    {"d3dx9_26.dll", "D3DXMatrixOrthoLH", 5, X_D3DXMatrixOrthoLH},
    {"d3dx9_26.dll", "D3DXMatrixPerspectiveLH", 5, X_D3DXMatrixPerspectiveLH},
    {"d3dx9_26.dll", "D3DXMatrixTranslation", 4, X_D3DXMatrixTranslation},
    {"d3dx9_26.dll", "D3DXVec4Transform", 3, X_D3DXVec4Transform},
    {"d3dx9_26.dll", "D3DXVec3Transform", 3, X_D3DXVec3Transform},
    {"d3dx9_26.dll", "D3DXVec3TransformNormal", 3, X_D3DXVec3TransformNormal},
    {"d3dx9_26.dll", "D3DXVec3TransformCoordArray", 6, X_D3DXVec3TransformCoordArray},
    {"d3dx9_26.dll", "D3DXVec3Normalize", 2, X_D3DXVec3Normalize},
};

static const ImportShim g_d3dx9_30_exports[] = {
    {"d3dx9_30.dll", "D3DXVec3Transform", 3, X_D3DXVec3Transform},
    {"d3dx9_30.dll", "D3DXMatrixInverse", 3, X_D3DX33MatrixInverse},
    {"d3dx9_30.dll", "D3DXCreateVolumeTextureFromFileInMemory", 4,
     X_D3DXCreateVolumeTextureFromFileInMemory},
    {"d3dx9_30.dll", "D3DXCreateCubeTextureFromFileInMemory", 4,
     X_D3DXCreateCubeTextureFromFileInMemory},
    {"d3dx9_30.dll", "D3DXLoadSurfaceFromSurface", 8, X_D3DXLoadSurfaceFromSurface},
    {"d3dx9_30.dll", "D3DXSaveSurfaceToFileA", 5, X_D3DXSaveSurfaceToFileA},
    {"d3dx9_30.dll", "D3DXCreateEffectPool", 1, X_D3DX33CreateEffectPool},
    {"d3dx9_30.dll", "D3DXCreateEffectFromResourceA", 9, X_D3DXCreateEffectFromResourceA},
    {"d3dx9_30.dll", "D3DXVec4Transform", 3, X_D3DXVec4Transform},
    {"d3dx9_30.dll", "D3DXMatrixPerspectiveLH", 5, X_D3DXMatrixPerspectiveLH},
    {"d3dx9_30.dll", "D3DXMatrixTranslation", 4, X_D3DXMatrixTranslation},
    {"d3dx9_30.dll", "D3DXVec3TransformCoordArray", 6, X_D3DXVec3TransformCoordArray},
    {"d3dx9_30.dll", "D3DXVec3Normalize", 2, X_D3DXVec3Normalize},
    {"d3dx9_30.dll", "D3DXVec3TransformNormal", 3, X_D3DXVec3TransformNormal},
    {"d3dx9_30.dll", "D3DXSaveSurfaceToFileInMemory", 5, X_D3DXSaveSurfaceToFileInMemory},
    {"d3dx9_30.dll", "D3DXFillVolumeTexture", 3, X_D3DXFillVolumeTexture},
    {"d3dx9_30.dll", "D3DXMatrixMultiply", 3, X_D3DX33MatrixMultiply},
    {"d3dx9_30.dll", "D3DXMatrixOrthoLH", 5, X_D3DXMatrixOrthoLH},
    {"d3dx9_30.dll", "D3DXMatrixTranspose", 2, X_D3DX33MatrixTranspose},
};

static const ImportShim g_d3dx9_40_exports[] = {
    // Maths (new to d3dx9_40).
    {"d3dx9_40.dll", "D3DXMatrixRotationY", 2, X_D3DXMatrixRotationY},
    {"d3dx9_40.dll", "D3DXMatrixRotationZ", 2, X_D3DXMatrixRotationZ},
    {"d3dx9_40.dll", "D3DXMatrixRotationAxis", 3, X_D3DXMatrixRotationAxis},
    {"d3dx9_40.dll", "D3DXMatrixRotationYawPitchRoll", 4, X_D3DXMatrixRotationYawPitchRoll},
    {"d3dx9_40.dll", "D3DXMatrixRotationQuaternion", 2, X_D3DXMatrixRotationQuaternion},
    {"d3dx9_40.dll", "D3DXMatrixTransformation", 7, X_D3DXMatrixTransformation},
    {"d3dx9_40.dll", "D3DXMatrixAffineTransformation", 5, X_D3DXMatrixAffineTransformation},
    {"d3dx9_40.dll", "D3DXQuaternionMultiply", 3, X_D3DXQuaternionMultiply},
    {"d3dx9_40.dll", "D3DXQuaternionRotationAxis", 3, X_D3DXQuaternionRotationAxis},
    {"d3dx9_40.dll", "D3DXQuaternionRotationMatrix", 2, X_D3DXQuaternionRotationMatrix},
    {"d3dx9_40.dll", "D3DXQuaternionRotationYawPitchRoll", 4, X_D3DXQuaternionRotationYawPitchRoll},
    {"d3dx9_40.dll", "D3DXVec3Project", 6, X_D3DXVec3Project},
    {"d3dx9_40.dll", "D3DXVec3Unproject", 6, X_D3DXVec3Unproject},
    {"d3dx9_40.dll", "D3DXVec2Normalize", 2, X_D3DXVec2Normalize},
    {"d3dx9_40.dll", "D3DXPlaneFromPoints", 4, X_D3DXPlaneFromPoints},
    {"d3dx9_40.dll", "D3DXPlaneNormalize", 2, X_D3DXPlaneNormalize},
    // Texture, effect and font entry points used through d3dx9_40.
    {"d3dx9_40.dll", "D3DXCreateEffect", 9, X_D3DXCreateEffect},
    {"d3dx9_40.dll", "D3DXCreateEffectCompiler", 7, X_D3DXCreateEffectCompiler},
    {"d3dx9_40.dll", "D3DXCreateTextureFromFileInMemoryEx", 15,
     X_D3DXCreateTextureFromFileInMemoryEx},
    {"d3dx9_40.dll", "D3DXCreateCubeTextureFromFileInMemoryEx", 14,
     X_D3DXCreateCubeTextureFromFileInMemoryEx},
    {"d3dx9_40.dll", "D3DXCreateVolumeTextureFromFileInMemoryEx", 16,
     X_D3DXCreateVolumeTextureFromFileInMemoryEx},
    {"d3dx9_40.dll", "D3DXCreateFontIndirectW", 3, imports_unsupported},
    // Shared with older d3dx9_* versions; re-keyed for the dll name Anno imports.
    {"d3dx9_40.dll", "D3DXGetImageInfoFromFileInMemory", 3, X_D3DXGetImageInfoFromFileInMemory},
    {"d3dx9_40.dll", "D3DXCreateTextureFromFileInMemory", 4, X_D3DXCreateTextureFromFileInMemory},
    {"d3dx9_40.dll", "D3DXCreateCubeTextureFromFileInMemory", 4,
     X_D3DXCreateCubeTextureFromFileInMemory},
    {"d3dx9_40.dll", "D3DXCreateVolumeTextureFromFileInMemory", 4,
     X_D3DXCreateVolumeTextureFromFileInMemory},
    {"d3dx9_40.dll", "D3DXCreateEffectPool", 1, X_D3DX33CreateEffectPool},
    {"d3dx9_40.dll", "D3DXCreateEffectFromResourceA", 9, X_D3DXCreateEffectFromResourceA},
    {"d3dx9_40.dll", "D3DXMatrixMultiply", 3, X_D3DX33MatrixMultiply},
    {"d3dx9_40.dll", "D3DXMatrixMultiplyTranspose", 3, X_D3DXMatrixMultiplyTranspose},
    {"d3dx9_40.dll", "D3DXMatrixInverse", 3, X_D3DX33MatrixInverse},
    {"d3dx9_40.dll", "D3DXMatrixTranspose", 2, X_D3DX33MatrixTranspose},
    {"d3dx9_40.dll", "D3DXMatrixTranslation", 4, X_D3DXMatrixTranslation},
    {"d3dx9_40.dll", "D3DXMatrixOrthoLH", 5, X_D3DXMatrixOrthoLH},
    {"d3dx9_40.dll", "D3DXMatrixPerspectiveLH", 5, X_D3DXMatrixPerspectiveLH},
    {"d3dx9_40.dll", "D3DXVec3Transform", 3, X_D3DXVec3Transform},
    {"d3dx9_40.dll", "D3DXVec3TransformNormal", 3, X_D3DXVec3TransformNormal},
    {"d3dx9_40.dll", "D3DXVec4Transform", 3, X_D3DXVec4Transform},
    {"d3dx9_40.dll", "D3DXVec3TransformCoordArray", 6, X_D3DXVec3TransformCoordArray},
    {"d3dx9_40.dll", "D3DXVec3Normalize", 2, X_D3DXVec3Normalize},
    {"d3dx9_40.dll", "D3DXCheckVersion", 2, X_D3DXCheckVersion},
    {"d3dx9_40.dll", "D3DXGetVertexShaderProfile", 1, X_D3DXGetVertexShaderProfile},
    {"d3dx9_40.dll", "D3DXGetPixelShaderProfile", 1, X_D3DXGetPixelShaderProfile},
    {"d3dx9_40.dll", "D3DXDebugMute", 1, X_D3DXDebugMute},
    {"d3dx9_40.dll", "D3DXLoadSurfaceFromSurface", 8, X_D3DXLoadSurfaceFromSurface},
    {"d3dx9_40.dll", "D3DXSaveSurfaceToFileA", 5, X_D3DXSaveSurfaceToFileA},
    {"d3dx9_40.dll", "D3DXSaveSurfaceToFileInMemory", 5, X_D3DXSaveSurfaceToFileInMemory},
};

#include "d3dx9_33_interfaces.inc"
#include "d3dx9_imports.inc"

void d3dx9_reset() {
    d3dx_shader_helpers_reset();
}

#include "com_host_slots.inc"

COM_HOST_SLOTS(d3dx9_33_ID3DXEffect, IF_D3DXEFFECT33, g_effect_33, false)
COM_HOST_SLOTS(d3dx9_33_ID3DXEffectPool, IF_D3DXEFFECTPOOL33, g_effect_pool_33, false)
COM_HOST_SLOTS(d3dx9_33_ID3DXBuffer, IF_D3DXBUFFER, g_buffer_33, false)
COM_HOST_SLOTS(d3dx9_33_ID3DXConstantTable, IF_D3DXCONSTANTTABLE, g_constant_table_33, false)
COM_HOST_SLOTS(d3dx9_33_ID3DXEffectCompiler, IF_D3DXEFFECTCOMPILER, g_effect_compiler_33, false)

void d3dx9_register() {
    static bool done = false;
    if (done)
        return;
    done = true;
    d3dx9_33_ID3DXEffect_host::define("d3dx9_33.dll", "ID3DXEffect");
    d3dx9_33_ID3DXEffectPool_host::define("d3dx9_33.dll", "ID3DXEffectPool");
    d3dx9_33_ID3DXBuffer_host::define("d3dx9_33.dll", "ID3DXBuffer");
    d3dx9_33_ID3DXConstantTable_host::define("d3dx9_33.dll", "ID3DXConstantTable");
    d3dx9_33_ID3DXEffectCompiler_host::define("d3dx9_33.dll", "ID3DXEffectCompiler");
    com_register_iid(IF_D3DXEFFECT33, IID_ID3DXEffect_33);
    com_register_iid(IF_D3DXEFFECTPOOL33, IID_ID3DXEffectPool_33);
    com_register_iid(IF_D3DXBUFFER, IID_ID3DXBuffer_33);
    com_register_iid(IF_D3DXCONSTANTTABLE, IID_ID3DXConstantTable_33);
    com_register_iid(IF_D3DXEFFECTCOMPILER, IID_ID3DXEffectCompiler_33);
    com_bind(IF_D3DXBUFFER, K_D3DXCONSTANTTABLE);
    com_bind(IF_D3DXCONSTANTTABLE, K_D3DXCONSTANTTABLE);
    com_bind(IF_D3DXEFFECT33, K_D3DXEFFECT);
    com_bind(IF_D3DXEFFECTPOOL33, K_D3DXEFFECTPOOL);
    com_bind(IF_D3DXEFFECTCOMPILER, K_D3DXEFFECTCOMPILER);
    com_set_destructor(K_D3DXEFFECT, d3dx_effect_destroy);
    com_set_destructor(K_D3DXEFFECTPOOL, d3dx_effect_pool_destroy);
    com_set_destructor(K_D3DXCONSTANTTABLE, d3dx_ctab_destroy);
    imports_register(g_d3dx9_exports, std::size(g_d3dx9_exports));
    imports_register(g_d3dx9_27_exports, std::size(g_d3dx9_27_exports));
    imports_register(g_d3dx9_30_exports, std::size(g_d3dx9_30_exports));
    imports_register(g_d3dx9_33_exports, std::size(g_d3dx9_33_exports));
    imports_register(g_d3dx9_40_exports, std::size(g_d3dx9_40_exports));
}
