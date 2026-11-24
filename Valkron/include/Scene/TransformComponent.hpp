#pragma once

#include "Scene/Component.hpp"
#include "Scene/Entity.hpp"

#include "glm/glm.hpp"
#include "glm/gtc/matrix_transform.hpp"

namespace Valkron {

    class VALKRON_API TransformComponent : public Component {
        public:
            TransformComponent() = default;

            explicit TransformComponent(const glm::vec3& position)
                : m_position(position) {}

            TransformComponent(const glm::vec3& position,
                               const glm::vec3& rotationDegrees,
                               const glm::vec3& scale)
                : m_position(position),
                  m_rotationDegrees(rotationDegrees),
                  m_scale(scale) {}

            void onAwake() override {
                markDirty();
            }

            void setPosition(const glm::vec3& position) {
                m_position = position;
                markDirty();
            }
            void setRotation(const glm::vec3& rotationDegrees) {
                m_rotationDegrees = rotationDegrees;
                markDirty();
            }
            void setScale(const glm::vec3& scale) {
                m_scale = scale;
                markDirty();
            }
            void setScale(float uniformScale) {
                m_scale = glm::vec3(uniformScale);
                markDirty();
            }

            void translate(const glm::vec3& delta) {
                m_position += delta;
                markDirty();
            }
            void rotate(const glm::vec3& deltaDegrees) {
                m_rotationDegrees += deltaDegrees;
                markDirty();
            }

            const glm::vec3& getPosition() const { return m_position; }
            const glm::vec3& getRotation() const { return m_rotationDegrees; }
            const glm::vec3& getScale() const { return m_scale; }

            const glm::mat4& getLocalMatrix() {
                if (m_dirty) {
                    recomputeLocal();
                    m_dirty = false;
                }
                return m_localMatrix;
            }

            const glm::mat4& getModelMatrix() {
                if (m_dirty) {
                    recomputeLocal();
                    m_dirty = false;
                }

                if (m_owner && m_owner->getParent()) {
                    auto* parentTransform = m_owner->getParent()->getComponent<TransformComponent>();
                    if (parentTransform) {
                        m_model = parentTransform->getModelMatrix() * m_localMatrix;
                        return m_model;
                    }
                }

                m_model = m_localMatrix;
                return m_model;
            }

        private:
            void markDirty() {
                m_dirty = true;
                if (m_owner) {
                    for (auto* child : m_owner->getChildren()) {
                        if (child) {
                            auto* childTransform = child->getComponent<TransformComponent>();
                            if (childTransform) {
                                childTransform->markDirty();
                            }
                        }
                    }
                }
            }

            void recomputeLocal() {
                m_localMatrix = glm::mat4(1.0f);
                m_localMatrix = glm::translate(m_localMatrix, m_position);
                m_localMatrix = glm::rotate(m_localMatrix, glm::radians(m_rotationDegrees.x), glm::vec3(1, 0, 0));
                m_localMatrix = glm::rotate(m_localMatrix, glm::radians(m_rotationDegrees.y), glm::vec3(0, 1, 0));
                m_localMatrix = glm::rotate(m_localMatrix, glm::radians(m_rotationDegrees.z), glm::vec3(0, 0, 1));
                m_localMatrix = glm::scale(m_localMatrix, m_scale);
            }

            glm::vec3 m_position{0.0f, 0.0f, 0.0f};
            glm::vec3 m_rotationDegrees{0.0f, 0.0f, 0.0f};
            glm::vec3 m_scale{1.0f, 1.0f, 1.0f};

            glm::mat4 m_localMatrix{1.0f};
            glm::mat4 m_model{1.0f};
            bool m_dirty = true;
    };

}
