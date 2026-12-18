#ifndef AEROS_HTML_REPORT_H
#define AEROS_HTML_REPORT_H
// =====================================================
// Инженерный самодостаточный HTML5+SVG отчёт Aeros Engine (CFD/LBM + FEM/CAE).
// Header-only модуль без зависимостей OpenGL/ImGui.
// Готов к открытию в браузере и печати в PDF (@media print).
// =====================================================

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

#include "aero_probe.h"
#include "mesh_doctor.h"
#include "study.h"
#include "fem_mesh.h"

struct HtmlReportCfdSummary {
    bool  hasModel       = false;
    std::string modelName;
    int   vertexCount    = 0;
    glm::vec3 boundsMin{0.0f};
    glm::vec3 boundsMax{0.0f};

    float flowSpeed      = 0.0f;
    float azimuthDeg     = 0.0f;
    float elevationDeg   = 0.0f;
    float airDensity     = 1.225f;
    float airTempK       = 288.15f;
    float airPressurePa  = 101325.0f;
    float reynolds       = 0.0f;
    float mach           = 0.0f;

    bool  lbmReady       = false;
    int   lbmNx = 0, lbmNy = 0, lbmNz = 0;
    int   lbmSteps       = 0;
    float lbmResRho      = 0.0f;
    float lbmResU        = 0.0f;
    float dragN          = 0.0f;
    float liftN          = 0.0f;
    float momentNm       = 0.0f;
    float clCd           = 0.0f;
    float cd             = 0.0f;
    float cl             = 0.0f;
    float refArea        = 1.0f;
    glm::vec3 cpCenter{0.0f};

    MeshAuditReport meshAudit;
    std::vector<AeroProbeSample> probes;
    std::vector<float> convergenceSeries;
};

namespace htmlrep_detail {

inline std::string escapeHtml(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (char c : s) {
        switch (c) {
            case '&':  out += "&amp;"; break;
            case '<':  out += "&lt;"; break;
            case '>':  out += "&gt;"; break;
            case '"':  out += "&quot;"; break;
            default:   out.push_back(c); break;
        }
    }
    return out;
}

inline std::string fmtNum(double v, int prec = 4) {
    if (!std::isfinite(v)) return "N/A";
    std::ostringstream ss;
    if (std::fabs(v) > 0.0 && (std::fabs(v) < 1e-3 || std::fabs(v) >= 1e6))
        ss << std::scientific << std::setprecision(3) << v;
    else
        ss << std::fixed << std::setprecision(prec) << v;
    return ss.str();
}

inline std::string buildSvgConvergenceChart(const std::vector<double>& values,
                                            const std::string& title,
                                            const std::string& yLabel,
                                            bool logScale) {
    const int W = 720, H = 220;
    const int padL = 68, padR = 20, padT = 32, padB = 34;
    const int plotW = W - padL - padR;
    const int plotH = H - padT - padB;

    std::ostringstream svg;
    svg << "<svg viewBox=\"0 0 " << W << " " << H << "\" width=\"100%\" height=\"" << H
        << "\" xmlns=\"http://www.w3.org/2000/svg\" style=\"background:#ffffff;border:1px solid #d5dbe3;border-radius:4px\">\n";
    svg << "<text x=\"" << padL << "\" y=\"20\" font-size=\"12\" font-weight=\"600\" fill=\"#1f2937\" font-family=\"sans-serif\">"
        << escapeHtml(title) << "</text>\n";

    if (values.size() < 2) {
        svg << "<text x=\"" << (W / 2) << "\" y=\"" << (H / 2)
            << "\" text-anchor=\"middle\" font-size=\"12\" fill=\"#6b7280\" font-family=\"sans-serif\">Insufficient history points</text>\n</svg>";
        return svg.str();
    }

    std::vector<double> yVals;
    yVals.reserve(values.size());
    for (double fv : values) {
        double v = std::isfinite(fv) ? fv : 0.0;
        if (logScale) v = std::log10(std::max(v, 1e-16));
        yVals.push_back(v);
    }
    double yMin = *std::min_element(yVals.begin(), yVals.end());
    double yMax = *std::max_element(yVals.begin(), yVals.end());
    if (std::fabs(yMax - yMin) < 1e-12) { yMin -= 1.0; yMax += 1.0; }

    for (int g = 0; g <= 4; ++g) {
        const double frac = (double)g / 4.0;
        const double py = padT + (1.0 - frac) * plotH;
        const double val = yMin + (yMax - yMin) * frac;
        svg << "<line x1=\"" << padL << "\" y1=\"" << py << "\" x2=\"" << (W - padR) << "\" y2=\"" << py
            << "\" stroke=\"#e5e7eb\" stroke-width=\"1\"/>\n";
        const double disp = logScale ? std::pow(10.0, val) : val;
        svg << "<text x=\"" << (padL - 6) << "\" y=\"" << (py + 4)
            << "\" text-anchor=\"end\" font-size=\"10\" fill=\"#6b7280\" font-family=\"monospace\">"
            << fmtNum(disp, 3) << "</text>\n";
    }

    svg << "<rect x=\"" << padL << "\" y=\"" << padT << "\" width=\"" << plotW << "\" height=\"" << plotH
        << "\" fill=\"none\" stroke=\"#9ca3af\" stroke-width=\"1\"/>\n";

    std::ostringstream pts;
    const size_t n = yVals.size();
    for (size_t i = 0; i < n; ++i) {
        const double px = padL + ((double)i / (double)(n - 1)) * plotW;
        const double frac = (yVals[i] - yMin) / (yMax - yMin);
        const double py = padT + (1.0 - frac) * plotH;
        if (i > 0) pts << ' ';
        pts << std::fixed << std::setprecision(1) << px << ',' << py;
    }
    svg << "<polyline fill=\"none\" stroke=\"#0f6cbd\" stroke-width=\"2\" points=\"" << pts.str() << "\"/>\n";
    svg << "<text x=\"" << (padL + plotW / 2) << "\" y=\"" << (H - 8)
        << "\" text-anchor=\"middle\" font-size=\"10\" fill=\"#6b7280\" font-family=\"sans-serif\">Iteration / Step (N="
        << n << ")</text>\n";
    svg << "<text x=\"14\" y=\"" << (padT + plotH / 2) << "\" transform=\"rotate(-90 14 " << (padT + plotH / 2)
        << ")\" text-anchor=\"middle\" font-size=\"10\" fill=\"#6b7280\" font-family=\"sans-serif\">"
        << escapeHtml(yLabel) << "</text>\n";
    svg << "</svg>";
    return svg.str();
}

} // namespace htmlrep_detail

inline std::string buildEngineeringHtmlReport(const HtmlReportCfdSummary& cfd,
                                              const StudyProject* study,
                                              const FemMesh* mesh,
                                              const std::string& appVersion = "1.49.0") {
    using namespace htmlrep_detail;

    char dateBuf[64] = "2026";
    {
        std::time_t now = std::time(nullptr);
        std::tm* tmPtr = std::localtime(&now);
        if (tmPtr) std::strftime(dateBuf, sizeof(dateBuf), "%Y-%m-%d %H:%M:%S", tmPtr);
    }

    std::ostringstream h;
    h << "<!DOCTYPE html>\n<html lang=\"ru\">\n<head>\n<meta charset=\"UTF-8\">\n"
      << "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1.0\">\n"
      << "<title>Aeros Engine — Engineering Report</title>\n"
      << "<style>\n"
      << "body{font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,Arial,sans-serif;margin:0;padding:24px;background:#f4f6f9;color:#1f2937;line-height:1.45;}\n"
      << ".page{max-width:980px;margin:0 auto;background:#fff;border:1px solid #d5dbe3;border-radius:6px;padding:28px 34px;box-shadow:0 2px 10px rgba(0,0,0,0.04);}\n"
      << "header{display:flex;justify-content:space-between;align-items:flex-end;border-bottom:2px solid #0f6cbd;padding-bottom:12px;margin-bottom:20px;}\n"
      << "h1{margin:0;font-size:22px;color:#0f172a;} .meta{font-size:12px;color:#64748b;text-align:right;}\n"
      << "h2{font-size:15px;color:#0f6cbd;text-transform:uppercase;letter-spacing:0.04em;margin:22px 0 10px;border-bottom:1px solid #e2e8f0;padding-bottom:4px;}\n"
      << ".kpi-grid{display:grid;grid-template-columns:repeat(4,1fr);gap:10px;margin:12px 0 18px;}\n"
      << ".kpi{background:#f8fafc;border:1px solid #e2e8f0;border-radius:4px;padding:10px 12px;}\n"
      << ".kpi .lbl{font-size:11px;color:#64748b;text-transform:uppercase;}\n"
      << ".kpi .val{font-size:18px;font-weight:700;color:#0f172a;margin-top:2px;font-variant-numeric:tabular-nums;}\n"
      << "table{width:100%;border-collapse:collapse;font-size:13px;margin:8px 0 14px;}\n"
      << "th,td{text-align:left;padding:7px 10px;border-bottom:1px solid #e5e7eb;}\n"
      << "th{background:#f1f5f9;font-weight:600;color:#334155;}\n"
      << ".badge-ok{display:inline-block;padding:2px 8px;border-radius:10px;background:#dcfce7;color:#166534;font-size:11px;font-weight:600;}\n"
      << ".badge-warn{display:inline-block;padding:2px 8px;border-radius:10px;background:#fef3c7;color:#92400e;font-size:11px;font-weight:600;}\n"
      << "footer{margin-top:24px;padding-top:10px;border-top:1px solid #e2e8f0;font-size:11px;color:#64748b;}\n"
      << "@media print{body{background:#fff;padding:0;}.page{box-shadow:none;border:none;max-width:none;padding:0;}}\n"
      << "</style>\n</head>\n<body>\n<div class=\"page\">\n";

    h << "<header>\n<div><h1>Aeros Engine — Engineering Simulation Report</h1>"
      << "<div style=\"font-size:13px;color:#475569;margin-top:4px\">"
      << (cfd.hasModel ? ("Model: <strong>" + escapeHtml(cfd.modelName) + "</strong>") : "CAE / CFD Study")
      << "</div></div>\n"
      << "<div class=\"meta\">Version v" << escapeHtml(appVersion) << "<br>Generated: " << escapeHtml(dateBuf) << "</div>\n"
      << "</header>\n";

    // KPI Cards
    h << "<div class=\"kpi-grid\">\n"
      << "<div class=\"kpi\"><div class=\"lbl\">Freestream Speed</div><div class=\"val\">" << fmtNum(cfd.flowSpeed, 2) << " m/s</div></div>\n"
      << "<div class=\"kpi\"><div class=\"lbl\">Reynolds Number</div><div class=\"val\">" << fmtNum(cfd.reynolds, 0) << "</div></div>\n"
      << "<div class=\"kpi\"><div class=\"lbl\">Drag / Lift (Cd / Cl)</div><div class=\"val\">" << fmtNum(cfd.cd, 4) << " / " << fmtNum(cfd.cl, 4) << "</div></div>\n"
      << "<div class=\"kpi\"><div class=\"lbl\">L/D Ratio (Cl/Cd)</div><div class=\"val\">" << fmtNum(cfd.clCd, 3) << "</div></div>\n"
      << "</div>\n";

    // Section 1: Geometry & Mesh Doctor
    if (cfd.hasModel) {
        const glm::vec3 sz = cfd.boundsMax - cfd.boundsMin;
        h << "<h2>1. Geometry &amp; Mesh Audit (Mesh Doctor)</h2>\n<table>\n"
          << "<tr><th>Parameter</th><th>Value</th><th>Parameter</th><th>Value</th></tr>\n"
          << "<tr><td>Triangles</td><td>" << cfd.meshAudit.triangleCount << "</td>"
          << "<td>Unique Vertices</td><td>" << cfd.meshAudit.uniqueVertexCount << "</td></tr>\n"
          << "<tr><td>Bounding Box (X &times; Y &times; Z)</td><td>"
          << fmtNum(sz.x, 3) << " &times; " << fmtNum(sz.y, 3) << " &times; " << fmtNum(sz.z, 3) << " m</td>"
          << "<td>Surface Area / Volume</td><td>"
          << fmtNum(cfd.meshAudit.surfaceArea, 4) << " m&sup2; / " << fmtNum(cfd.meshAudit.signedVolume, 5) << " m&sup3;</td></tr>\n"
          << "<tr><td>Watertight Status</td><td>"
          << (cfd.meshAudit.isWatertight()
                  ? "<span class=\"badge-ok\">Watertight</span>"
                  : "<span class=\"badge-warn\">Open / Non-manifold edges detected</span>")
          << "</td><td>Boundary / Non-manifold / Flipped</td><td>"
          << cfd.meshAudit.boundaryEdges << " / " << cfd.meshAudit.nonManifoldEdges << " / " << cfd.meshAudit.inconsistentEdges
          << "</td></tr>\n</table>\n";
    }

    // Section 2: CFD / LBM Aerodynamics
    h << "<h2>2. CFD / LBM Aerodynamic Summary</h2>\n<table>\n"
      << "<tr><th>Quantity</th><th>Value</th><th>Quantity</th><th>Value</th></tr>\n"
      << "<tr><td>Flow Direction (Az / El)</td><td>" << fmtNum(cfd.azimuthDeg, 1) << "&deg; / " << fmtNum(cfd.elevationDeg, 1) << "&deg;</td>"
      << "<td>Mach Number</td><td>" << fmtNum(cfd.mach, 4) << "</td></tr>\n"
      << "<tr><td>Air Density / Temp / Pressure</td><td>" << fmtNum(cfd.airDensity, 4) << " kg/m&sup3;, "
      << fmtNum(cfd.airTempK, 2) << " K, " << fmtNum(cfd.airPressurePa, 0) << " Pa</td>"
      << "<td>Reference Area (A_ref)</td><td>" << fmtNum(cfd.refArea, 4) << " m&sup2;</td></tr>\n"
      << "<tr><td>LBM Grid &amp; Steps</td><td>"
      << (cfd.lbmReady ? (std::to_string(cfd.lbmNx) + "&times;" + std::to_string(cfd.lbmNy) + "&times;" + std::to_string(cfd.lbmNz) + " (" + std::to_string(cfd.lbmSteps) + " steps)") : "Not initialized")
      << "</td><td>Residuals (drho / dU)</td><td>" << fmtNum(cfd.lbmResRho) << " / " << fmtNum(cfd.lbmResU) << "</td></tr>\n"
      << "<tr><td>Forces: Drag / Lift / Moment</td><td>" << fmtNum(cfd.dragN, 3) << " N / " << fmtNum(cfd.liftN, 3) << " N / " << fmtNum(cfd.momentNm, 3) << " N&middot;m</td>"
      << "<td>Center of Pressure</td><td>(" << fmtNum(cfd.cpCenter.x, 3) << ", " << fmtNum(cfd.cpCenter.y, 3) << ", " << fmtNum(cfd.cpCenter.z, 3) << ") m</td></tr>\n"
      << "</table>\n";

    if (cfd.convergenceSeries.size() >= 2) {
        std::vector<double> convD(cfd.convergenceSeries.begin(), cfd.convergenceSeries.end());
        h << buildSvgConvergenceChart(convD,
                                      "CFD Drag / Convergence History",
                                      "Value", false)
          << "\n";
    }

    // Section 3: Pinned 3D Flow Probes
    if (!cfd.probes.empty()) {
        h << "<h2>3. Pinned 3D Flow Probe Points (" << cfd.probes.size() << ")</h2>\n<table>\n"
          << "<tr><th>#</th><th>Source</th><th>Coordinates (m)</th><th>|V| (m/s)</th><th>Mach</th><th>Cp</th><th>Pressure (Pa)</th><th>T (K)</th></tr>\n";
        for (size_t i = 0; i < cfd.probes.size(); ++i) {
            const AeroProbeSample& p = cfd.probes[i];
            h << "<tr><td>" << (i + 1) << "</td><td>" << (p.hitModel ? "Surface" : "Slice") << "</td>"
              << "<td>(" << fmtNum(p.worldPos.x, 3) << ", " << fmtNum(p.worldPos.y, 3) << ", " << fmtNum(p.worldPos.z, 3) << ")</td>"
              << "<td>" << fmtNum(p.speed, 3) << "</td><td>" << fmtNum(p.mach, 4) << "</td>"
              << "<td>" << fmtNum(p.cp, 4) << "</td><td>" << fmtNum(p.pressurePa, 2) << "</td>"
              << "<td>" << fmtNum(p.temperatureK, 2) << "</td></tr>\n";
        }
        h << "</table>\n";
    }

    // Section 4: FEM / Structural & Thermal Study
    if (study && (study->results.valid || !study->materials.empty())) {
        h << "<h2>4. CAE / FEM Study (" << escapeHtml(study->name) << ")</h2>\n<table>\n"
          << "<tr><th>Parameter</th><th>Value</th><th>Parameter</th><th>Value</th></tr>\n"
          << "<tr><td>Analysis Type</td><td>" << escapeHtml(studyAnalysisName(study->analysis)) << "</td>"
          << "<td>FEM Mesh</td><td>"
          << (mesh ? (std::to_string(mesh->nodeCount) + " nodes / " + std::to_string(mesh->elemCount) + " elems") : "N/A")
          << "</td></tr>\n";
        if (study->results.valid) {
            h << "<tr><td>Max Displacement</td><td>" << fmtNum(study->results.maxDisplacement * 1000.0, 4) << " mm</td>"
              << "<td>Max Von Mises Stress</td><td>" << fmtNum(study->results.maxVonMises / 1e6, 3) << " MPa</td></tr>\n"
              << "<tr><td>Strain Energy</td><td>" << fmtNum(study->results.strainEnergy, 4) << " J</td>"
              << "<td>Final Residual / Iters</td><td>" << fmtNum(study->results.finalResidual) << " (" << study->results.iterations << " iters)</td></tr>\n";
        }
        h << "</table>\n";
        if (study->results.residualHistory.size() >= 2) {
            h << buildSvgConvergenceChart(study->results.residualHistory,
                                          "FEM Solver Convergence (log10 residual)",
                                          "log10(Residual)", true)
              << "\n";
        }
    }

    h << "<footer>Generated by Aeros Engine v" << escapeHtml(appVersion)
      << ". Print this page (Ctrl+P) to save as PDF.</footer>\n"
      << "</div>\n</body>\n</html>\n";
    return h.str();
}

inline bool writeEngineeringHtmlReportFile(const std::string& path,
                                           const HtmlReportCfdSummary& cfd,
                                           const StudyProject* study,
                                           const FemMesh* mesh,
                                           const std::string& appVersion = "1.49.0") {
    if (path.empty()) return false;
    const std::string html = buildEngineeringHtmlReport(cfd, study, mesh, appVersion);
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f.write(html.data(), (std::streamsize)html.size());
    return f.good();
}

#endif // AEROS_HTML_REPORT_H
