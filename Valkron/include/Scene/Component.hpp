#pragma once

#include "Core/Core.hpp"
#include "Event/Event.hpp"

namespace Valkron {

    class Entity;

    class VALKRON_API Component {
        public:
            virtual ~Component() = default;

            virtual void onAttach(Entity&) {}
            virtual void onDetach(Entity&) {}

            virtual void onAwake() {}
            virtual void onEnable() {}
            virtual void onStart() {}
            virtual void onUpdate(float) {}
            virtual void onLateUpdate(float) {}
            virtual void onFixedUpdate(float) {}
            virtual void onDisable() {}
            virtual void onDestroy() {}

            virtual void onRender() {}
            virtual void onEvent(Event&) {}

            Entity* getOwner() const { return m_owner; }

        protected:
            Entity* m_owner = nullptr;
            friend class Entity;
    };

}
