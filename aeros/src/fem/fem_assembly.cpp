// =====================================================
// Aeros CAE — сборка матриц элемента, граничных условий/нагрузок,
// оператор K*u по цветовым группам, напряжения, реакции и тепловые потоки.
// =====================================================
#include "../fem_solver.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#ifdef _OPENMP
#include <omp.h>
#endif

void femElasticD(double E, double nu, double D[6][6]) {
    const double c = E / ((1.0 + nu) * (1.0 - 2.0 * nu));
    for (int i = 0; i < 6; ++i) for (int j = 0; j < 6; ++j) D[i][j] = 0.0;
    const double s = (1.0 - 2.0 * nu) * 0.5;
    D[0][0] = D[1][1] = D[2][2] = c * (1.0 - nu);
    D[0][1] = D[0][2] = D[1][0] = D[1][2] = D[2][0] = D[2][1] = c * nu;
    D[3][3] = D[4][4] = D[5][5] = c * s;
}

bool femBuildElemMatrices(FemElemMat& em, double hx, double hy, double hz,
                          double E, double nu, double kCond,
                          bool needElastic, bool needThermal) {
    em = FemElemMat();
    if (!(hx > 0) || !(hy > 0) || !(hz > 0)) return false;
    em.volume = hx * hy * hz;
    const double detJ = em.volume / 8.0;
    const double i2x = 2.0 / hx, i2y = 2.0 / hy, i2z = 2.0 / hz;

    if (needElastic) {
        if (!(E > 0) || !(nu > -1.0) || !(nu < 0.5)) return false;
        double D[6][6];
        femElasticD(E, nu, D);
        double B[6][24];
        for (int g = 0; g < 8; ++g) {
            const double s = 1.0 / std::sqrt(3.0);
            const double xi = ((g & 1) ? s : -s);
            const double et = ((g & 2) ? s : -s);
            const double ze = ((g & 4) ? s : -s);
            for (int r = 0; r < 6; ++r) for (int c = 0; c < 24; ++c) B[r][c] = 0.0;
            for (int a = 0; a < 8; ++a) {
                double dxi, det, dze;
                femShapeGrad(a, xi, et, ze, dxi, det, dze);
                const double dx = dxi * i2x, dy = det * i2y, dz = dze * i2z;
                B[0][3*a+0] = dx;
                B[1][3*a+1] = dy;
                B[2][3*a+2] = dz;
                B[3][3*a+0] = dy; B[3][3*a+1] = dx;
                B[4][3*a+0] = dz; B[4][3*a+2] = dx;
                B[5][3*a+1] = dz; B[5][3*a+2] = dy;
            }
            double DB[6][24];
            for (int r = 0; r < 6; ++r)
                for (int c = 0; c < 24; ++c) {
                    double s2 = 0.0;
                    for (int m = 0; m < 6; ++m) s2 += D[r][m] * B[m][c];
                    DB[r][c] = s2;
                }
            for (int r = 0; r < 24; ++r)
                for (int c = 0; c < 24; ++c) {
                    double s2 = 0.0;
                    for (int m = 0; m < 6; ++m) s2 += B[m][r] * DB[m][c];
                    em.Ke[r*24 + c] += s2 * detJ;
                }
        }
        for (int r = 0; r < 24; ++r) em.diagE[r] = em.Ke[r*24 + r];
        em.elasticReady = true;
    }

    if (needThermal) {
        if (!(kCond > 0)) return false;
        double G[3][8];
        for (int g = 0; g < 8; ++g) {
            const double s = 1.0 / std::sqrt(3.0);
            const double xi = ((g & 1) ? s : -s);
            const double et = ((g & 2) ? s : -s);
            const double ze = ((g & 4) ? s : -s);
            for (int a = 0; a < 8; ++a) {
                double dxi, det, dze;
                femShapeGrad(a, xi, et, ze, dxi, det, dze);
                G[0][a] = dxi * i2x; G[1][a] = det * i2y; G[2][a] = dze * i2z;
            }
            for (int r = 0; r < 8; ++r)
                for (int c = 0; c < 8; ++c) {
                    double s2 = G[0][r]*G[0][c] + G[1][r]*G[1][c] + G[2][r]*G[2][c];
                    em.Kt[r*8 + c] += kCond * s2 * detJ;
                }
        }
        for (int r = 0; r < 8; ++r) em.diagT[r] = em.Kt[r*8 + r];
        em.thermalReady = true;
    }
    return needElastic ? em.elasticReady : em.thermalReady;
}

void FemOperator::prepare(const FemMesh& m, bool isThermal) {
    mesh = &m; thermal = isThermal;
    const int ncomp = isThermal ? 1 : 3;
    ndof = m.nodeCount * ncomp;
    orderElem.clear();
    groupStart.assign(9, 0);
    robinNode.assign((size_t)m.nodeCount, 0.0);
    robinFlow.assign((size_t)m.nodeCount, 0.0);
    std::vector<std::vector<int>> g(8);
    for (int e = 0; e < m.elemCount; ++e) {
        const int i = m.elemI[e], j = m.elemJ[e], k = m.elemK[e];
        const int col = (i & 1) | ((j & 1) << 1) | ((k & 1) << 2);
        g[col].push_back(e);
    }
    int acc = 0;
    for (int c = 0; c < 8; ++c) {
        groupStart[c] = acc;
        for (int e : g[c]) orderElem.push_back(e);
        acc += (int)g[c].size();
    }
    groupStart[8] = acc;
}

void FemOperator::apply(const std::vector<double>& u, std::vector<double>& Ku) const {
    std::fill(Ku.begin(), Ku.end(), 0.0);
    if (!mesh) return;
    const double* Kmat = thermal ? &em.Kt[0] : &em.Ke[0];
    int nodes[8];
    for (int c = 0; c < 8; ++c) {
        const int b0 = groupStart[c], b1 = groupStart[c+1];
        if (thermal) {
            #ifdef _OPENMP
            #pragma omp parallel for schedule(static) private(nodes)
            #endif
            for (int t = b0; t < b1; ++t) {
                const int e = orderElem[t];
                mesh->elemNodesByIdx(e, nodes);
                double ue[8], ke[8];
                for (int a = 0; a < 8; ++a) ue[a] = u[(size_t)nodes[a]];
                for (int r = 0; r < 8; ++r) {
                    const double* row = Kmat + r * 8;
                    double s = 0.0;
                    for (int q = 0; q < 8; ++q) s += row[q] * ue[q];
                    ke[r] = s;
                }
                for (int a = 0; a < 8; ++a) Ku[(size_t)nodes[a]] += ke[a];
            }
        } else {
            #ifdef _OPENMP
            #pragma omp parallel for schedule(static) private(nodes)
            #endif
            for (int t = b0; t < b1; ++t) {
                const int e = orderElem[t];
                mesh->elemNodesByIdx(e, nodes);
                double ue[24], ke[24];
                for (int a = 0; a < 8; ++a) {
                    const int base = nodes[a] * 3;
                    ue[3*a + 0] = u[(size_t)base + 0];
                    ue[3*a + 1] = u[(size_t)base + 1];
                    ue[3*a + 2] = u[(size_t)base + 2];
                }
                for (int r = 0; r < 24; ++r) {
                    const double* row = Kmat + r * 24;
                    double s = 0.0;
                    for (int q = 0; q < 24; ++q) s += row[q] * ue[q];
                    ke[r] = s;
                }
                for (int a = 0; a < 8; ++a) {
                    const int base = nodes[a] * 3;
                    Ku[(size_t)base + 0] += ke[3*a + 0];
                    Ku[(size_t)base + 1] += ke[3*a + 1];
                    Ku[(size_t)base + 2] += ke[3*a + 2];
                }
            }
        }
    }
    if (!robinNode.empty()) {
        #ifdef _OPENMP
        #pragma omp parallel for schedule(static)
        #endif
        for (int i = 0; i < (int)robinNode.size(); ++i) {
            const double h = robinNode[(size_t)i];
            if (h != 0.0) Ku[(size_t)i] += h * u[(size_t)i];
        }
    }
}

bool femSetupSystem(const FemMesh& mesh, const StudyProject& pr, bool thermal,
                    FemOperator& op, FemSystemSetup& sys, std::string& err) {
    err.clear();
    sys.warnings.clear();
    const StudyMaterial& mat = pr.material();
    if (!femBuildElemMatrices(op.em, mesh.hx, mesh.hy, mesh.hz,
                              mat.youngE, mat.poisson, mat.conductivity,
                              !thermal, thermal)) {
        err = "не удалось собрать элементные матрицы: проверьте свойства материала";
        return false;
    }
    op.prepare(mesh, thermal);
    const int ncomp = thermal ? 1 : 3;
    const int ndof = mesh.nodeCount * ncomp;
    sys.f.assign((size_t)ndof, 0.0);
    sys.fixed.assign((size_t)ndof, 0);
    sys.prescribed.assign((size_t)ndof, 0.0);
    sys.diag.assign((size_t)ndof, 0.0);
    sys.appliedLoadSum = 0.0;
    sys.totalHeatRate = 0.0;

    {
        const int en = thermal ? 8 : 24;
        const double* dsrc = thermal ? &op.em.diagT[0] : &op.em.diagE[0];
        int nodes[8];
        for (int e = 0; e < mesh.elemCount; ++e) {
            mesh.elemNodesByIdx(e, nodes);
            for (int a = 0; a < en; ++a) {
                const int ni = thermal ? a : (a / 3);
                const int ci = thermal ? 0 : (a % 3);
                const int d = nodes[ni] * ncomp + ci;
                sys.diag[(size_t)d] += dsrc[a];
            }
        }
    }

    const double tol = femMeshTolerance(mesh);

    for (const StudyLoad& l : pr.loads) {
        if (!l.enabled) continue;
        if (thermal && l.kind == StudyBCKind::HeatGeneration) {
            int nodes[8];
            const double Q = l.value;
            const double contrib = Q * op.em.volume / 8.0;
            int cnt = 0;
            for (int e = 0; e < mesh.elemCount; ++e) {
                const double cx = mesh.ox + (mesh.elemI[e] + 0.5) * mesh.hx;
                const double cy = mesh.oy + (mesh.elemJ[e] + 0.5) * mesh.hy;
                const double cz = mesh.oz + (mesh.elemK[e] + 0.5) * mesh.hz;
                if (!l.region.contains(cx, cy, cz, tol)) continue;
                mesh.elemNodesByIdx(e, nodes);
                for (int a = 0; a < 8; ++a) { sys.f[(size_t)nodes[a]] += contrib; cnt++; }
                sys.totalHeatRate += Q * op.em.volume;
            }
            if (cnt == 0) sys.warnings.push_back("тепловыделение «" + l.name + "»: под условие не попал ни один элемент");
        }
        if (!thermal && l.kind == StudyBCKind::Gravity) {
            int nodes[8];
            const double contrib = mat.density * op.em.volume / 8.0;
            for (int e = 0; e < mesh.elemCount; ++e) {
                mesh.elemNodesByIdx(e, nodes);
                for (int a = 0; a < 8; ++a) {
                    sys.f[(size_t)nodes[a]*3 + 0] += contrib * l.vx;
                    sys.f[(size_t)nodes[a]*3 + 1] += contrib * l.vy;
                    sys.f[(size_t)nodes[a]*3 + 2] += contrib * l.vz;
                }
            }
            sys.appliedLoadSum += mat.density * mesh.volume *
                                  std::sqrt(l.vx*l.vx + l.vy*l.vy + l.vz*l.vz);
        }
    }

    for (const StudyLoad& l : pr.loads) {
        if (!l.enabled) continue;
        if (thermal) {
            if (l.kind != StudyBCKind::Temperature) continue;
            int hit = 0;
            for (int nd = 0; nd < mesh.nodeCount; ++nd) {
                if (!femNodeInBox(mesh, nd, l.region.minX, l.region.minY, l.region.minZ,
                                  l.region.maxX, l.region.maxY, l.region.maxZ, tol)) continue;
                if (!l.region.regionOnFacePlane(mesh.nodeX(nd), mesh.nodeY(nd), mesh.nodeZ(nd), tol)) continue;
                if (l.region.onlyBoundary && !mesh.nodeIsBoundary[(size_t)nd]) continue;
                sys.fixed[(size_t)nd] = 1;
                sys.prescribed[(size_t)nd] = l.value;
                hit++;
            }
            if (hit == 0) sys.warnings.push_back("температура «" + l.name + "»: под условие не попал ни один узел");
        } else {
            if (l.kind == StudyBCKind::Fixed || l.kind == StudyBCKind::Displacement) {
                int hit = 0;
                for (int nd = 0; nd < mesh.nodeCount; ++nd) {
                    if (!femNodeInBox(mesh, nd, l.region.minX, l.region.minY, l.region.minZ,
                                      l.region.maxX, l.region.maxY, l.region.maxZ, tol)) continue;
                    if (!l.region.regionOnFacePlane(mesh.nodeX(nd), mesh.nodeY(nd), mesh.nodeZ(nd), tol)) continue;
                    if (l.region.onlyBoundary && !mesh.nodeIsBoundary[(size_t)nd]) continue;
                    const double ux = (l.kind == StudyBCKind::Fixed) ? 0.0 : l.vx;
                    const double uy = (l.kind == StudyBCKind::Fixed) ? 0.0 : l.vy;
                    const double uz = (l.kind == StudyBCKind::Fixed) ? 0.0 : l.vz;
                    for (int c = 0; c < 3; ++c) {
                        sys.fixed[(size_t)nd*3 + c] = 1;
                        sys.prescribed[(size_t)nd*3 + c] = (c == 0) ? ux : (c == 1 ? uy : uz);
                    }
                    hit++;
                }
                if (hit == 0) sys.warnings.push_back(
                    std::string(l.kind == StudyBCKind::Fixed ? "защемление «" : "перемещение «") + l.name +
                    "»: под условие не попал ни один узел — проверьте область");
            } else if (l.kind == StudyBCKind::Force) {
                std::vector<int> sel;
                for (int nd = 0; nd < mesh.nodeCount; ++nd) {
                    if (!femNodeInBox(mesh, nd, l.region.minX, l.region.minY, l.region.minZ,
                                      l.region.maxX, l.region.maxY, l.region.maxZ, tol)) continue;
                    if (!l.region.regionOnFacePlane(mesh.nodeX(nd), mesh.nodeY(nd), mesh.nodeZ(nd), tol)) continue;
                    if (l.region.onlyBoundary && !mesh.nodeIsBoundary[(size_t)nd]) continue;
                    sel.push_back(nd);
                }
                if (sel.empty()) {
                    sys.warnings.push_back("сила «" + l.name + "»: под условие не попал ни один узел");
                } else {
                    const double w = 1.0 / (double)sel.size();
                    for (int nd : sel) {
                        sys.f[(size_t)nd*3 + 0] += l.vx * w;
                        sys.f[(size_t)nd*3 + 1] += l.vy * w;
                        sys.f[(size_t)nd*3 + 2] += l.vz * w;
                    }
                    sys.appliedLoadSum += std::sqrt(l.vx*l.vx + l.vy*l.vy + l.vz*l.vz);
                }
            }
        }
    }

    for (const StudyLoad& l : pr.loads) {
        if (!l.enabled) continue;
        if (thermal) {
            if (l.kind != StudyBCKind::HeatFlux && l.kind != StudyBCKind::Convection) continue;
            int hit = 0;
            for (const FemMesh::Face& fc : mesh.faces) {
                if (!l.region.contains(fc.cx, fc.cy, fc.cz, tol)) continue;
                if (!l.region.matchesNormal(fc.nx, fc.ny, fc.nz)) continue;
                hit++;
                if (l.kind == StudyBCKind::HeatFlux) {
                    const double contrib = l.value * fc.area / 4.0;
                    for (int q = 0; q < 4; ++q) sys.f[(size_t)fc.nodes[q]] += contrib;
                    sys.totalHeatRate += l.value * fc.area;
                } else {
                    const double hA4 = l.value * fc.area / 4.0;
                    for (int q = 0; q < 4; ++q) {
                        sys.f[(size_t)fc.nodes[q]] += hA4 * l.ambient;
                        op.robinNode[(size_t)fc.nodes[q]] += hA4;
                        op.robinFlow[(size_t)fc.nodes[q]] += hA4 * l.ambient;
                        sys.diag[(size_t)fc.nodes[q]] += hA4;
                    }
                }
            }
            if (hit == 0) sys.warnings.push_back(std::string(studyBCKindName(l.kind)) +
                                                 " «" + l.name + "»: под условие не попала ни одна внешняя грань");
        } else if (l.kind == StudyBCKind::Pressure) {
            int hit = 0;
            for (const FemMesh::Face& fc : mesh.faces) {
                if (!l.region.contains(fc.cx, fc.cy, fc.cz, tol)) continue;
                if (!l.region.matchesNormal(fc.nx, fc.ny, fc.nz)) continue;
                hit++;
                const double w = l.value * fc.area * 0.25;
                for (int q = 0; q < 4; ++q) {
                    sys.f[(size_t)fc.nodes[q]*3 + 0] += w * fc.nx;
                    sys.f[(size_t)fc.nodes[q]*3 + 1] += w * fc.ny;
                    sys.f[(size_t)fc.nodes[q]*3 + 2] += w * fc.nz;
                }
                sys.appliedLoadSum += std::fabs(l.value) * fc.area;
            }
            if (hit == 0) sys.warnings.push_back("давление «" + l.name +
                                                 "»: под условие не попала ни одна внешняя грань");
        }
    }

    if (!thermal && pr.cfdLoadsApplied && pr.cfdNodalForces.size() == (size_t)ndof) {
        double sx = 0.0, sy = 0.0, sz = 0.0;
        for (int nd = 0; nd < mesh.nodeCount; ++nd) {
            const double fx = pr.cfdNodalForces[(size_t)nd*3 + 0];
            const double fy = pr.cfdNodalForces[(size_t)nd*3 + 1];
            const double fz = pr.cfdNodalForces[(size_t)nd*3 + 2];
            sys.f[(size_t)nd*3 + 0] += fx;
            sys.f[(size_t)nd*3 + 1] += fy;
            sys.f[(size_t)nd*3 + 2] += fz;
            sx += fx; sy += fy; sz += fz;
        }
        sys.appliedLoadSum += std::sqrt(sx*sx + sy*sy + sz*sz);
    }

    if (ndof <= 0) { err = "в сетке нет узлов"; return false; }
    return true;
}

void femElemStress(const FemMesh& mesh, double E, double nu,
                   const std::vector<double>& u, int denseElem, double sigma[6]) {
    int nodes[8];
    mesh.elemNodesByIdx(denseElem, nodes);
    double ue[24];
    for (int a = 0; a < 8; ++a)
        for (int c = 0; c < 3; ++c)
            ue[3*a + c] = u[(size_t)nodes[a]*3 + c];

    const double i2x = 2.0 / mesh.hx, i2y = 2.0 / mesh.hy, i2z = 2.0 / mesh.hz;
    double D[6][6];
    femElasticD(E, nu, D);
    for (int r = 0; r < 6; ++r) sigma[r] = 0.0;

    double B[6][24], eps6[6];
    const double gs = 1.0 / std::sqrt(3.0);
    for (int g = 0; g < 8; ++g) {
        const double xi = ((g & 1) ? gs : -gs), et = ((g & 2) ? gs : -gs), ze = ((g & 4) ? gs : -gs);
        for (int r = 0; r < 6; ++r) for (int c = 0; c < 24; ++c) B[r][c] = 0.0;
        for (int a = 0; a < 8; ++a) {
            double dxi, det, dze;
            femShapeGrad(a, xi, et, ze, dxi, det, dze);
            const double dx = dxi * i2x, dy = det * i2y, dz = dze * i2z;
            B[0][3*a+0] = dx;
            B[1][3*a+1] = dy;
            B[2][3*a+2] = dz;
            B[3][3*a+0] = dy; B[3][3*a+1] = dx;
            B[4][3*a+0] = dz; B[4][3*a+2] = dx;
            B[5][3*a+1] = dz; B[5][3*a+2] = dy;
        }
        for (int r = 0; r < 6; ++r) {
            double e = 0.0;
            for (int c = 0; c < 24; ++c) e += B[r][c] * ue[c];
            eps6[r] = e;
        }
        for (int r = 0; r < 6; ++r) {
            double sg = 0.0;
            for (int c = 0; c < 6; ++c) sg += D[r][c] * eps6[c];
            sigma[r] += sg * 0.125;
        }
    }
}

void femNodalStresses(const FemMesh& mesh, double E, double nu,
                      const std::vector<double>& u, StudyResults& res) {
    const int n = mesh.nodeCount;
    res.sxx.assign((size_t)n, 0.0); res.syy.assign((size_t)n, 0.0); res.szz.assign((size_t)n, 0.0);
    res.sxy.assign((size_t)n, 0.0); res.sxz.assign((size_t)n, 0.0); res.syz.assign((size_t)n, 0.0);
    res.vonMises.assign((size_t)n, 0.0);
    std::vector<double> cnt((size_t)n, 0.0);
    double sigma[6];
    int nodes[8];
    for (int e = 0; e < mesh.elemCount; ++e) {
        femElemStress(mesh, E, nu, u, e, sigma);
        mesh.elemNodesByIdx(e, nodes);
        for (int a = 0; a < 8; ++a) {
            const int nd = nodes[a];
            if (nd < 0) continue;
            res.sxx[(size_t)nd] += sigma[0];
            res.syy[(size_t)nd] += sigma[1];
            res.szz[(size_t)nd] += sigma[2];
            res.sxy[(size_t)nd] += sigma[3];
            res.sxz[(size_t)nd] += sigma[4];
            res.syz[(size_t)nd] += sigma[5];
            cnt[(size_t)nd] += 1.0;
        }
    }
    res.maxVonMises = 0.0;
    for (int i = 0; i < n; ++i) {
        if (cnt[i] > 0.0) {
            const double inv = 1.0 / cnt[i];
            res.sxx[(size_t)i] *= inv; res.syy[(size_t)i] *= inv; res.szz[(size_t)i] *= inv;
            res.sxy[(size_t)i] *= inv; res.sxz[(size_t)i] *= inv; res.syz[(size_t)i] *= inv;
        }
        res.vonMises[(size_t)i] = femVonMises(res.sxx[(size_t)i], res.syy[(size_t)i], res.szz[(size_t)i],
                                              res.sxy[(size_t)i], res.sxz[(size_t)i], res.syz[(size_t)i]);
        if (res.vonMises[(size_t)i] > res.maxVonMises) res.maxVonMises = res.vonMises[(size_t)i];
    }
}

void femReactions(const FemOperator& op, const std::vector<double>& u,
                  const std::vector<double>& f, const std::vector<char>& fixed,
                  StudyResults& res) {
    const int n = (int)f.size();
    std::vector<double> Ku((size_t)n, 0.0);
    op.apply(u, Ku);
    const int nn = op.mesh ? op.mesh->nodeCount : 0;
    res.rx.assign((size_t)nn, 0.0);
    res.ry.assign((size_t)nn, 0.0);
    res.rz.assign((size_t)nn, 0.0);
    double sx = 0, sy = 0, sz = 0;
    for (int i = 0; i < n; ++i) {
        if (!fixed[i]) continue;
        const double R = Ku[(size_t)i] - f[(size_t)i];
        const int nd = i / 3, c = i % 3;
        if (nd < 0 || nd >= nn) continue;
        if (c == 0) { res.rx[(size_t)nd] += R; sx += R; }
        else if (c == 1) { res.ry[(size_t)nd] += R; sy += R; }
        else { res.rz[(size_t)nd] += R; sz += R; }
    }
    res.reactionResultant = std::sqrt(sx*sx + sy*sy + sz*sz);
}

void femHeatReactions(const FemOperator& op, const std::vector<double>& T,
                      const std::vector<double>& f, const std::vector<char>& fixed,
                      StudyResults& res) {
    const int n = (int)f.size();
    std::vector<double> KT((size_t)n, 0.0);
    op.apply(T, KT);
    const int nn = op.mesh ? op.mesh->nodeCount : 0;
    res.heatReaction.assign((size_t)nn, 0.0);
    double in = 0.0, out = 0.0;
    for (int i = 0; i < n; ++i) {
        if (!fixed[i]) continue;
        const double R = KT[(size_t)i] - f[(size_t)i];
        if (!std::isfinite(R)) continue;
        if (i < nn) res.heatReaction[(size_t)i] += R;
        if (R > 0.0) in += R; else out -= R;
    }
    double conv = 0.0;
    for (size_t i = 0; i < op.robinNode.size(); ++i) {
        if (op.robinNode[i] == 0.0) continue;
        const double q = op.robinNode[i] * T[i] - op.robinFlow[i];
        if (std::isfinite(q)) conv += q;
        if ((int)i < nn) res.heatReaction[i] += q;
    }
    res.heatRateConvective = conv;
    if (conv > 0.0) out += conv; else in -= conv;
    res.heatRateIn = in;
    res.heatRateOut = out;
}

double femStrainEnergy(const FemOperator& op, const std::vector<double>& u) {
    std::vector<double> Ku(u.size(), 0.0);
    op.apply(u, Ku);
    double s = 0.0;
    for (size_t i = 0; i < u.size(); ++i) s += u[i] * Ku[i];
    return 0.5 * s;
}

void femNodalHeatFlux(const FemMesh& mesh, double kCond,
                      const std::vector<double>& T, StudyResults& res) {
    const int n = mesh.nodeCount;
    res.qx.assign((size_t)n, 0.0); res.qy.assign((size_t)n, 0.0); res.qz.assign((size_t)n, 0.0);
    res.heatFluxMag.assign((size_t)n, 0.0);
    std::vector<double> cnt((size_t)n, 0.0);
    const double i2x = 2.0 / mesh.hx, i2y = 2.0 / mesh.hy, i2z = 2.0 / mesh.hz;
    int nodes[8];
    res.maxHeatFlux = 0.0;
    for (int e = 0; e < mesh.elemCount; ++e) {
        mesh.elemNodesByIdx(e, nodes);
        double gx = 0, gy = 0, gz = 0;
        for (int a = 0; a < 8; ++a) {
            double dxi, det, dze;
            femShapeGrad(a, 0.0, 0.0, 0.0, dxi, det, dze);
            const double t = T[(size_t)nodes[a]];
            gx += dxi * i2x * t;
            gy += det * i2y * t;
            gz += dze * i2z * t;
        }
        const double qxe = -kCond * gx, qye = -kCond * gy, qze = -kCond * gz;
        for (int a = 0; a < 8; ++a) {
            const int nd = nodes[a];
            if (nd < 0) continue;
            res.qx[(size_t)nd] += qxe; res.qy[(size_t)nd] += qye; res.qz[(size_t)nd] += qze;
            cnt[(size_t)nd] += 1.0;
        }
    }
    for (int i = 0; i < n; ++i) {
        if (cnt[i] > 0.0) {
            const double inv = 1.0 / cnt[i];
            res.qx[(size_t)i] *= inv; res.qy[(size_t)i] *= inv; res.qz[(size_t)i] *= inv;
        }
        const double m = std::sqrt(res.qx[(size_t)i]*res.qx[(size_t)i] +
                                   res.qy[(size_t)i]*res.qy[(size_t)i] +
                                   res.qz[(size_t)i]*res.qz[(size_t)i]);
        res.heatFluxMag[(size_t)i] = m;
        if (m > res.maxHeatFlux) res.maxHeatFlux = m;
    }
}
