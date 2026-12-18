#ifndef MODEL_H
#define MODEL_H
// =====================================================
// Загрузка модели и подготовка всех данных сцены
// =====================================================

#include <string>
#include <glm/glm.hpp>

struct NacaWingConfig;

bool loadModel(const std::string& path);

// v1.34.0 — демонстрационное тело без файла (главное меню / стартовый экран).
// kind: 0 — сфера, 1 — крыло, 2 — дирижабль (см. demo_geometry.h). Тело
// проходит тот же путь подготовки сцены, что и STL: воксельная сетка, SDF,
// решатель, частицы. Возвращает false, если геометрию построить не удалось
// (тогда сцена не меняется).
bool loadDemoBody(int kind);

// Генератор параметрического крыла NACA 4-digit (см. naca_airfoil.h).
bool loadGeneratedWing(const NacaWingConfig& cfg);

// Ремонт активной сетки (Mesh Doctor): удаление вырожденных треугольников,
// закрытие отверстий и выравнивание внешних нормалей с перестройкой сцены.
bool repairActiveMesh(bool fillHoles = true);

// Повторная загрузка текущей модели (STL или демо-тела) с новым разрешением сетки.
bool reloadActiveModel();

// v1.46.0 — трансформация активной модели (сдвиг, поворот X/Y/Z в градусах,
// масштаб, прижатие к земле minBB.y = 0) с перестройкой воксельной сетки и LBM.
bool transformActiveModel(const glm::vec3& translate, const glm::vec3& rotDeg,
                          float scaleFactor, bool dropToGround);

#endif // MODEL_H
