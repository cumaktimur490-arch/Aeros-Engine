#ifndef AEROS_CAE_UI_H
#define AEROS_CAE_UI_H
// =====================================================
// Aeros Engine — редактор инженерных исследований (CAE-часть интерфейса)
//
// Заголовок объявляет состояние и точки входа CAE-оболочки. Реализации
// вынесены в подмодули aeros/src/ui/:
//   * cae_project_ops.cpp   — синхронизация геометрии, сетка, решатель, экспорт;
//   * cae_study_panel.cpp   — дерево и свойства исследования;
//   * cae_results_panel.cpp — дерево, свойства и нижние вкладки результатов;
//   * cae_menu.cpp          — главное меню, горячие клавиши, строка состояния.
// =====================================================

#include <imgui.h>
#include <glm/glm.hpp>

#include <string>
#include <vector>
#include <functional>
#include <thread>
#include <atomic>

#include "globals.h"
#include "atmosphere.h"
#include "version.h"
#include "lang.h"
#include "debug_log.h"
#include "study.h"
#include "fem_mesh.h"
#include "fem_solver.h"
#include "results_view.h"
#include "ui_layout.h"
#include "ui_dock.h"
#include "camera_benchmark.h"

// Идентификаторы узлов дерева исследования.
enum CaeStudySel {
    CAE_STUDY_ANALYSIS  = 1,
    CAE_STUDY_GEOMETRY  = 2,
    CAE_STUDY_MATERIALS = 3,
    CAE_STUDY_LOADS     = 4,
    CAE_STUDY_MESH      = 5,
    CAE_STUDY_SOLVER    = 6,
    CAE_STUDY_UNITS     = 7,
    CAE_STUDY_RESULTS   = 8,
    CAE_STUDY_MAT_BASE  = 100,   // + индекс материала
    CAE_STUDY_LOAD_BASE = 1000   // + индекс условия
};

// Идентификаторы узлов дерева результатов.
enum CaeResultSel {
    CAE_RES_LEGEND = 1,
    CAE_RES_PROBE  = 2,
    CAE_RES_SLICE  = 3,
    CAE_RES_PLOT   = 4,
    CAE_RES_TABLE  = 5,
    CAE_RES_CONV   = 6,
    CAE_RES_EXPORT = 7,
    CAE_RES_FIELD_BASE = 100   // + индекс поля из resultFieldTable
};

struct CaeMessage {
    int level = 0;          // 0 = инфо, 1 = предупреждение, 2 = ошибка
    std::string category;
    std::string text;
};

struct CaeAsyncSolveState {
    std::atomic<bool>   running{false};
    std::atomic<bool>   cancelRequested{false};
    std::atomic<bool>   finished{false};
    std::atomic<double> progress{0.0};
    bool                lastOk = false;
    std::string         errMsg;
    StudyResults        pendingResults;
    std::thread         worker;

    ~CaeAsyncSolveState() {
        cancelRequested.store(true, std::memory_order_relaxed);
        if (worker.joinable()) worker.join();
    }
};

// --- Состояние и операции проекта (cae_project_ops.cpp) ---
FemMesh& caeMesh();
std::vector<CaeMessage>& caeMessages();
void caeLog(int level, const char* category, const char* fmt, ...);
void caeClearMessages();

bool caeSyncGeometry();
bool caeBuildMesh();
bool caeApplyCfdPressureToFem();

CaeAsyncSolveState& caeAsyncSolve();
void caeFinalizeSolveResult(StudyProject& pr, bool ok, const std::string& err);
bool caeSolve(bool rebuildMesh);
void caeSolveCancel();
void caePollAsyncSolve();
bool caeSolveStartAsync(bool rebuildMesh);
bool caeApplyFieldToGeometry();
void caeRunMeshConvergence();

bool caeExportCSV();
bool caeExportReport();
bool caeExportHtmlReport();
bool caeSaveStudyPath(const std::string& path);
bool caeSaveStudy();
bool caeLoadStudyPath(const std::string& path);
bool caeLoadStudy();
const char* caeAutosavePath();
bool caeAutosaveNow();
void caeAutosaveTick(bool enabled, float intervalSeconds = 300.0f);
void caeAutosaveClear();

bool caeOpenModelPath(const std::string& path);
bool caeLoadDemoBody(int kind);

// --- Панели исследования (cae_study_panel.cpp) ---
int caeNodeState(const StudyProject& pr, const char* nodeName);
int caeRootState(const StudyProject& pr);
bool caeInputSI(const char* label, double* si, const StudyUnits& u, double unitSize,
                const char* unitName, double step = 0.0);
void caeTextSI(const char* label, double si, double unitSize, const char* unitName);
void caeDrawStudyTree();
const char* caeStudySelName(int sel);
void caeDrawStudyProps();

// --- Панели и вкладки результатов (cae_results_panel.cpp) ---
const char* caeResultSelName(int sel);
void caeDrawResultsSummary(const StudyProject& pr, const StudyUnits& u);
void caeDrawResultsTree();
ImU32 caeRampColorU32(float t);
void caeDrawResultsProps();
void caeDrawBottomConvergence();
void caeDrawBottomPlots();
void caeDrawBottomResults();
void caeDrawBottomMessages();

// --- Меню, горячие клавиши и строка состояния (cae_menu.cpp) ---
std::function<void()>& caeLuaMenuHook();
void caeDrawMainMenu(UiLayoutState& st);
void caeHandleShortcuts(UiLayoutState& st);
void caeSyncLegacyLayout(const UiLayoutState& st);
void caeDrawStatusBarCae(int workspace);

#endif // AEROS_CAE_UI_H
