#pragma once

#include "Scene/Component.hpp"

namespace Valkron {

    class VALKRON_API AnimationComponent : public Component {
        public:
            ~AnimationComponent() override = default;

            void onAwake() override {
                m_elapsed = 0.0f;
            }

            void onUpdate(float deltaTime) override {
                if (m_playing) {
                    m_elapsed += deltaTime * m_speed;
                }
            }

            void play() { m_playing = true; }
            void pause() { m_playing = false; }
            void stop() {
                m_playing = false;
                m_elapsed = 0.0f;
            }

            void setSpeed(float speed) { m_speed = speed; }
            float getSpeed() const { return m_speed; }
            float getElapsed() const { return m_elapsed; }
            bool isPlaying() const { return m_playing; }

        protected:
            float m_elapsed = 0.0f;
            float m_speed = 1.0f;
            bool m_playing = false;
    };

}
