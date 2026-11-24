#pragma once

#include "Scene/Component.hpp"

#include <string>

namespace Valkron {

    class VALKRON_API AudioComponent : public Component {
        public:
            ~AudioComponent() override = default;

            void onAwake() override {}
            void onDestroy() override {}

            void setSourceName(const std::string& name) { m_sourceName = name; }
            const std::string& getSourceName() const { return m_sourceName; }

            void setLooping(bool looping) { m_looping = looping; }
            bool isLooping() const { return m_looping; }

            virtual void play() {}
            virtual void pause() {}
            virtual void stop() {}

        protected:
            std::string m_sourceName;
            bool m_looping = false;
    };

}
