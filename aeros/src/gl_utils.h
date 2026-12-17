#ifndef GL_UTILS_H
#define GL_UTILS_H

#include "render_backend.h"

// OpenGL renderer wrapper (реализация в gl_utils.cpp)
class OpenGLRenderer : public IRenderer {
public:
    bool init(GLFWwindow* window, const RendererConfig& cfg) override;
    void shutdown() override;
    bool beginFrame() override;
    void endFrame() override;
    void resize(int w, int h) override;
    void clearColor(glm::vec3 color) override;
    void drawModel(const std::vector<float>& vertices, const std::vector<float>& normals,
                   const std::vector<float>& colors, const glm::mat4& mvp) override;
    void drawParticles(const std::vector<float>& positions, const std::vector<float>& colors,
                       float pointSize, int count) override;
    void drawLines(const std::vector<float>& vertices, glm::vec3 color, float width) override;
    RendererAPI getAPI() const override { return RendererAPI::OpenGL; }
    const char* getAPIName() const override { return "OpenGL 4.6"; }
    float getFrameTimeMs() const override { return frameTimeMs; }
    bool isInitialized() const override { return initialized; }
private:
    bool initialized = false;
    float frameTimeMs = 0.0f;
    GLFWwindow* win = nullptr;
};

unsigned int compileProgram(const char* vsSrc, const char* fsSrc);
void createBoundingBoxVAO();
void createAxesVAO(float size);
void createObstacleSphere(int stacks, int slices);
void createGroundPlane(float size);
void createGrid(float size, int divisions);
void createSlicePlane(int axis, float pos01);
void renderCFDSliceGL(unsigned int modelShaderProgram,
                      const float* modelMat4, const float* viewMat4, const float* projMat4,
                      float alpha);
void renderInterestingGL(unsigned int particleShaderProgram,
                         unsigned int lineShaderProgram,
                         const float* modelMat4, const float* viewMat4, const float* projMat4);
void renderViewportGradientGL(const glm::vec3& bgCol, bool isLight);
void renderMainSceneGL(unsigned int groundShaderProgram,
                       unsigned int modelShaderProgram,
                       unsigned int lineShaderProgram,
                       unsigned int particleShaderProgram,
                       const glm::mat4& model,
                       const glm::mat4& view,
                       const glm::mat4& projection,
                       const glm::vec3& cameraPos,
                       const glm::vec3& lightPos,
                       const glm::vec3& lightColor,
                       bool modelInFrustum);
void cleanupGLResources();

#endif // GL_UTILS_H
