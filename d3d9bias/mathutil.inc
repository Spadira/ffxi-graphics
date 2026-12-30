// Small matrix helpers for the lamp code.

// Row-major 4x4 matrix helpers in double precision. Recovering a mesh's world matrix from WVP needs an
// inverse of view * projection, and float loses too much there.
static void mul4(const double* a, const double* b, double* out) {
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            double v = 0;
            for (int k = 0; k < 4; k++) v += a[i * 4 + k] * b[k * 4 + j];
            out[i * 4 + j] = v;
        }
}
static bool inv4(const double* m, double* out) {
    double a[4][8];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 8; j++) a[i][j] = j < 4 ? m[i * 4 + j] : (j - 4 == i ? 1.0 : 0.0);
    for (int c = 0; c < 4; c++) {
        int piv = c;
        for (int r = c + 1; r < 4; r++) if (fabs(a[r][c]) > fabs(a[piv][c])) piv = r;
        if (fabs(a[piv][c]) < 1e-12) return false;
        if (piv != c) for (int j = 0; j < 8; j++) { double t = a[c][j]; a[c][j] = a[piv][j]; a[piv][j] = t; }
        double d = a[c][c];
        for (int j = 0; j < 8; j++) a[c][j] /= d;
        for (int r = 0; r < 4; r++) {
            if (r == c) continue;
            double f = a[r][c];
            if (f != 0) for (int j = 0; j < 8; j++) a[r][j] -= f * a[c][j];
        }
    }
    for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) out[i * 4 + j] = a[i][j + 4];
    return true;
}

static void xform(const double* p, const double* m, double* out) {  // row vector [p 1] * m
    for (int j = 0; j < 3; j++) out[j] = p[0] * m[j] + p[1] * m[4 + j] + p[2] * m[8 + j] + m[12 + j];
}
// Two lamp positions closer than 5 cm are the same lamp (the game re-sends them every draw).
static bool sameSpot(const double* a, const double* b) {
    return fabs(a[0] - b[0]) < 0.05 && fabs(a[1] - b[1]) < 0.05 && fabs(a[2] - b[2]) < 0.05;
}
