#pragma once

#include "Core/Core.hpp"
#include "Core/Log.hpp"
#include "Window/Window.hpp"
#include "Input/InputManager.hpp"
#include "Renderer/Renderer.hpp"
#include "Application/Layer.hpp"
#include "Scene/SceneManager.hpp"

#include <memory>
#include <vector>

namespace Valkron {

    class VALKRON_API Application {
        public:
            Application();
            virtual ~Application();

            int run();

            Window* getWindow() const { return m_window.get(); }
            InputManager& getInputManager() { return m_inputManager; }
            bool isRunning() const { return m_isRunning; }
            void quit() { m_isRunning = false; }

            void pushLayer(Layer* layer);
            void popLayer();

            SceneManager& getSceneManager() { return m_sceneManager; }
            const SceneManager& getSceneManager() const { return m_sceneManager; }

            Scene* getScene() { return m_sceneManager.getActiveScene(); }

        protected:
            virtual void onInit() {}
            virtual void onShutdown() {}
            virtual void onUpdate(float deltaTime) { (void)deltaTime; }
            virtual void onRender() {}
            virtual void onEvent(Event& event);
            virtual void onWindowResize(int width, int height);

            void updateLayers(float deltaTime);
            void renderLayers();

        private:
            bool m_isRunning = true;
            std::unique_ptr<Window> m_window;
            InputManager& m_inputManager = InputManager::getInstance();
            std::vector<Layer*> m_layers;
            SceneManager m_sceneManager;
            float m_fixedAccumulator = 0.0f;
            float m_fixedTimestep = 1.0f / 60.0f;
    };

}
