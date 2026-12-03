#ifndef AEROS_RENDER_BACKEND_H
#define AEROS_RENDER_BACKEND_H
// =====================================================
// Единый абстрактный интерфейс бэкендов рендеринга (OpenGL / Vulkan).
//
// Этот заголовок НЕ подключает <glad/glad.h>, <GLFW/glfw3.h>, <vulkan/vulkan.h>
// и ImGui, поэтому слой визуализации (aeros_viz: model.cpp, forces.cpp,
// streamlines.cpp, interesting.cpp) компилируется без графических API.
// =====================================================

#include <glm/glm.hpp>
#include <cstdint>
#include <vector>

struct GLFWwindow;

enum class RendererAPI {
    OpenGL = 0,
    Vulkan = 1,
    Auto = 2 // выбирает лучший доступный (сейчас — OpenGL, Vulkan только явно)
};

struct RendererConfig {
    RendererAPI api = RendererAPI::Auto;
    bool enableValidation = false;
    bool vsync = true;
    int msaaSamples = 1;
    bool enableFSR = false;
    bool enableFG = false;
};

// Абстрактный рендерер кадра и сцены
class IRenderer {
public:
    virtual ~IRenderer() = default;
    virtual bool init(GLFWwindow* window, const RendererConfig& cfg) = 0;
    virtual void shutdown() = 0;
    virtual bool beginFrame() = 0;
    virtual void endFrame() = 0;
    virtual void resize(int w, int h) = 0;
    virtual void clearColor(glm::vec3 color) = 0;
    virtual void drawModel(const std::vector<float>& vertices, const std::vector<float>& normals,
                           const std::vector<float>& colors, const glm::mat4& mvp) = 0;
    virtual void drawParticles(const std::vector<float>& positions, const std::vector<float>& colors,
                               float pointSize, int count) = 0;
    virtual void drawLines(const std::vector<float>& vertices, glm::vec3 color, float width) = 0;
    virtual RendererAPI getAPI() const = 0;
    virtual const char* getAPIName() const = 0;
    virtual float getFrameTimeMs() const = 0;
    virtual bool isInitialized() const = 0;

    // ---------- Сцена для альтернативных бэкендов (Vulkan) ----------
    virtual bool isVulkanBackend() const { return false; }
    virtual void beginScene(const glm::mat4& viewProj, const glm::mat4& model,
                            glm::vec3 cameraPos, glm::vec3 lightWorld, bool lighting) {
        (void)viewProj; (void)model; (void)cameraPos; (void)lightWorld; (void)lighting;
    }
    virtual void sceneGroundPlane(glm::vec3 center, float halfSize, float groundY,
                                  glm::vec3 color, float alpha) {
        (void)center; (void)halfSize; (void)groundY; (void)color; (void)alpha;
    }
    virtual void sceneGrid(glm::vec3 center, float halfSize, float groundY, int divisions,
                           glm::vec3 color, float alpha) {
        (void)center; (void)halfSize; (void)groundY; (void)divisions; (void)color; (void)alpha;
    }
    virtual void sceneModel(const float* verts, const float* norms, const float* colors,
                            int count, glm::vec3 tint) {
        (void)verts; (void)norms; (void)colors; (void)count; (void)tint;
    }
    virtual void sceneParticles(const float* positions, const float* colors, int count,
                                float pointSize) {
        (void)positions; (void)colors; (void)count; (void)pointSize;
    }
    virtual void sceneTriangles(const float* verts, const float* norms, const float* colors,
                                int count, const glm::mat4& modelMatrix, glm::vec3 tint,
                                float alpha) {
        (void)verts; (void)norms; (void)colors; (void)count; (void)modelMatrix; (void)tint; (void)alpha;
    }
    virtual void sceneCachedTriangles(const float* verts, const float* norms, const float* colors,
                                      int count, const glm::mat4& modelMatrix, glm::vec3 tint,
                                      float alpha, uint64_t revision) {
        (void)revision;
        sceneTriangles(verts, norms, colors, count, modelMatrix, tint, alpha);
    }
    virtual void sceneSetLighting(bool lighting) { (void)lighting; }
    virtual void sceneLines(const float* verts, int count, glm::vec3 tint, float alpha,
                            float width, const glm::mat4& modelMatrix) {
        (void)verts; (void)count; (void)tint; (void)alpha; (void)width; (void)modelMatrix;
    }
    virtual void flushScene() {}
    virtual bool initUiBackend() { return false; }
    virtual void shutdownUiBackend() {}
    virtual void uiNewFrame() {}
    virtual void uiRender() {}
    virtual void setVSync(bool) {}
    virtual bool captureScreenshotRGBA(std::vector<unsigned char>& outRGBA, int& outW, int& outH) {
        (void)outRGBA; (void)outW; (void)outH;
        return false;
    }
};

// Глобальное состояние активного бэкенда
extern IRenderer* g_renderer;
extern RendererAPI g_currentAPI;
extern RendererConfig g_rendererConfig;

bool initRenderer(GLFWwindow* window, RendererAPI api = RendererAPI::Auto);
void shutdownRenderer();
bool isRendererVulkan();
bool isRendererOpenGL();
const char* getRendererName();
void setRendererAPI(RendererAPI api);
RendererAPI getRendererAPI();

inline bool glBackendActive() {
    return !isRendererVulkan();
}

// Абстрактные выгрузки геометрии визуализации в GPU (реализованы в aeros_render).
// В OpenGL-ветке обновляют VAO/VBO; в Vulkan-ветке являются no-op, так как
// Vulkan читает CPU-буферы сцены и отслеживает ревизии напрямую.
void renderUploadModelMesh(const std::vector<float>& vertices, const std::vector<float>& normals);
void renderUploadModelColors(const std::vector<float>& colors);
void renderUploadStreamlines(const std::vector<float>& verts);
void renderUploadLiftDragArrows(const std::vector<float>& verts);
void renderRebuildSceneHelpers(float maxDim);
void renderCleanupBackendResources();

#endif // AEROS_RENDER_BACKEND_H
