#include "pxr/pxr.h"
#include "renderManager.h"

#include "pxr/external/boost/python.hpp"
#include "pxr/external/boost/python/class.hpp"
#include "pxr/external/boost/python/def.hpp"

#include "pxr/external/boost/python/dict.hpp"
#include "pxr/external/boost/python/overloads.hpp"

PXR_NAMESPACE_USING_DIRECTIVE

using namespace pxr_boost::python;

namespace {

using This = HdPassthroughRenderManager;

// Stages are taken as UsdStagePtr (weak), the USD convention for wrapped
// functions that don't take ownership. Taking UsdStageRefPtr made the
// Python -> C++ conversion transfer ownership of the stage away from the
// caller's Python object, so the stage was destroyed when the manager
// released it, leaving the caller with an expired stage.

void
_Render(This &self, const UsdStagePtr &stage)
{
    self.Render(UsdStageRefPtr(stage));
}

void
_RenderAtTime(This &self, const UsdStagePtr &stage, const UsdTimeCode &time)
{
    self.Render(UsdStageRefPtr(stage), time);
}

void
_RenderAnimation(This &self, const UsdStagePtr &stage,
                 double start, double end, double stride)
{
    self.RenderAnimation(UsdStageRefPtr(stage), start, end, stride);
}

UsdTimeCode
_GetCanonicalTime(const UsdStagePtr &stage)
{
    return This::GetCanonicalTime(UsdStageRefPtr(stage));
}

dict
_GetDebugCounts(const This &self)
{
    dict result;
    for (auto const &kv : self.GetDebugCounts()) {
        result[kv.first] = kv.second;
    }
    return result;
}

} // anonymous namespace

void
wrapRenderManager()
{
    // Can't nest this in render manager because we need to declare it before the
    // Initialize function
    class_<This::RenderSettings>("RenderSettings")
        .def_readwrite("refineLevel", &This::RenderSettings::refineLevel)
        ;

    class_<This, noncopyable>("RenderManager")
        .def(init<>())
        .def("Initialize", &This::Initialize, arg("settings")=This::RenderSettings())
        .def("Render", &_Render, (arg("stage")))
        .def("Render", &_RenderAtTime, (arg("stage"), arg("time")))
        .def("RenderAnimation", &_RenderAnimation,
             (arg("stage"), arg("start"), arg("end"), arg("stride")=1.0))
        .def("Cleanup", &This::Cleanup)
        .def("GetDebugCounts", &_GetDebugCounts)

        .def("GetCanonicalTime", &_GetCanonicalTime, (arg("stage")))
        .staticmethod("GetCanonicalTime")

        .def("GetRenderData", &This::GetRenderData,
             return_value_policy<return_by_value>())

        .def("GetSceneDelegateId", &This::GetSceneDelegateId)
        .staticmethod("GetSceneDelegateId")
        ;

}
