// Copyright 2023-2024 DreamWorks Animation LLC
// SPDX-License-Identifier: Apache-2.0

#include "ValueConverter.h"

#include <scene_rdl2/render/logging/logging.h>

#include <pxr/usd/sdf/assetPath.h>

namespace hdMoonray {

using scene_rdl2::logging::Logger;

static void _clearBinding(SceneObject* sceneObj, const Attribute* attribute)
{
    if (attribute->isBindable())
        sceneObj->setBinding(*attribute,nullptr);
}

template<typename T>
static void _set(SceneObject* sceneObj, const Attribute* attribute, const T& value) {
    sceneObj->set(AttributeKey<T>(*attribute), value);
}

// Need class wrapper to allow partial specialization
template <typename T, typename H>
struct RefConverter { static const T& _(const H&); };

// cases where hydra and rdl2 use the same type
template<typename T>
struct RefConverter<T,T> { static const T& _(const T& v) { return v; }};

// cases where the types can be cast in-place
#define PTRCAST(T,H)                                                     \
    template<> struct RefConverter<T,H> { static const T& _(const H& v) { return reinterpret_cast<const T&>(v); }}

PTRCAST(Bool, bool);
PTRCAST(Double, double);
PTRCAST(Float, float);
PTRCAST(Int, int);
PTRCAST(Long, long);
PTRCAST(String, std::string);

PTRCAST(Vec2f, pxr::GfVec2f);
PTRCAST(Vec2d, pxr::GfVec2d);
PTRCAST(Vec3f, pxr::GfVec3f);
PTRCAST(Rgb,   pxr::GfVec3f);
PTRCAST(Rgb,   pxr::GfVec4f); // does not work for vector<Rgb>!
PTRCAST(Vec3d, pxr::GfVec3d);
PTRCAST(Vec4f, pxr::GfVec4f);
PTRCAST(Rgba,  pxr::GfVec4f);
PTRCAST(Vec4d, pxr::GfVec4d);
PTRCAST(Mat3f, pxr::GfMatrix3f);
PTRCAST(Mat3d, pxr::GfMatrix3d);
PTRCAST(Mat4f, pxr::GfMatrix4f);
PTRCAST(Mat4d, pxr::GfMatrix4d);

// Token to string
template<> struct RefConverter<String, pxr::TfToken> {
    static const String& _(const pxr::TfToken& v) { return v.GetString(); }
};

// use first entry of vector
template<> struct RefConverter<Float, pxr::GfVec3f> {
    static const Float& _(const pxr::GfVec3f& v) { return v[0]; }
};

template <typename T, typename H>
static const T& _convertRef(const H& h) { return RefConverter<T,H>::_(h); }

template <typename T, typename H>
static bool _setAttributeRef(SceneObject* sceneObj, const Attribute* attribute, const pxr::VtValue& val)
{
    if (val.IsHolding<H>()) {
        _set(sceneObj, attribute, _convertRef<T,H>(val.UncheckedGet<H>()));
        _clearBinding(sceneObj,attribute);
        return true;
    } else {
        return false;
    }
}

// True when val holds a VtArray<H>; *out receives its element only when it
// has exactly one, so empty and longer arrays still fail conversion.
template <typename H>
static bool _unwrapSingle(const pxr::VtValue& val, pxr::VtValue* out)
{
    if (val.IsHolding<pxr::VtArray<H>>()) {
        const pxr::VtArray<H>& arr = val.UncheckedGet<pxr::VtArray<H>>();
        if (arr.size() == 1) {
            *out = pxr::VtValue(arr[0]);
        }
        return true;
    }
    return false;
}

static pxr::VtValue _unwrapSingleElement(const Attribute* attribute, const pxr::VtValue& val)
{
    // other exporters write constant primvars as one-element arrays
    pxr::VtValue out;
    switch (attribute->getType()) {
    case TYPE_BOOL: case TYPE_INT: case TYPE_LONG: case TYPE_FLOAT: case TYPE_DOUBLE:
    case TYPE_STRING: case TYPE_RGB: case TYPE_RGBA:
    case TYPE_VEC2F: case TYPE_VEC2D: case TYPE_VEC3F: case TYPE_VEC3D:
    case TYPE_VEC4F: case TYPE_VEC4D:
    case TYPE_MAT3F: case TYPE_MAT3D: case TYPE_MAT4F: case TYPE_MAT4D:
        break;
    default:
        return out;
    }
    (void)(_unwrapSingle<bool>(val, &out) || _unwrapSingle<int>(val, &out) ||
    _unwrapSingle<long>(val, &out) || _unwrapSingle<float>(val, &out) ||
    _unwrapSingle<double>(val, &out) || _unwrapSingle<std::string>(val, &out) ||
    _unwrapSingle<pxr::TfToken>(val, &out) || _unwrapSingle<pxr::SdfAssetPath>(val, &out) ||
    _unwrapSingle<pxr::GfVec2f>(val, &out) || _unwrapSingle<pxr::GfVec2d>(val, &out) ||
    _unwrapSingle<pxr::GfVec3f>(val, &out) || _unwrapSingle<pxr::GfVec3d>(val, &out) ||
    _unwrapSingle<pxr::GfVec4f>(val, &out) || _unwrapSingle<pxr::GfVec4d>(val, &out) ||
    _unwrapSingle<pxr::GfMatrix3f>(val, &out) || _unwrapSingle<pxr::GfMatrix3d>(val, &out) ||
    _unwrapSingle<pxr::GfMatrix4f>(val, &out) || _unwrapSingle<pxr::GfMatrix4d>(val, &out));
    return out;
}

// Non-reference version for when a new object must be constructed
template <typename T, typename H>
struct Converter { static T _(const H& v) { return v; } };

// Arrays of the types that can be cast in-place
template<typename T, typename H>
struct Converter<std::vector<T>, pxr::VtArray<H>>
{
    static std::vector<T> _(const pxr::VtArray<H>& v) {
        const T* p = &(RefConverter<T,H>::_(v[0]));
        return std::vector<T>(p, p + v.size());
    }
};

// Rdl2 uses a deque rather than a vector for bool arrays
template<>
struct Converter<BoolVector, pxr::VtArray<bool>>
{
    static BoolVector _(const pxr::VtArray<bool>& v) {
        return BoolVector(&v[0], &v[0] + v.size());
    }
};

// float->double converters
template<>
struct Converter<Vec3d, pxr::GfVec3f>
{
    static Vec3d _(const pxr::GfVec3f& v) {
        return Vec3d(v[0],v[1],v[2]);
    }
};

template<>
struct Converter<Mat3f, pxr::GfMatrix3d>
{
    static Mat3f _(const pxr::GfMatrix3d& v) {
        const double* d = v.GetArray();
        return Mat3f(d[0],d[1],d[2],
                     d[3],d[4],d[5],
                     d[6],d[7],d[8]);
    }
};

template<>
struct Converter<Mat4f, pxr::GfMatrix4d>
{
    static Mat4f _(const pxr::GfMatrix4d& v) {
        const double* d = v.GetArray();
        return Mat4f(d[0], d[1], d[2], d[3],
                     d[4], d[5], d[6], d[7],
                     d[8], d[9], d[10],d[11],
                     d[12],d[13],d[14],d[15]);
    }
};

template <typename T, typename H>
static T _convert(const H& h) { return Converter<T,H>::_(h); }

template <typename T, typename H>
static bool _setAttribute(SceneObject* sceneObj, const Attribute* attribute, const pxr::VtValue& val)
{
    if (val.IsHolding<H>()) {
        _set(sceneObj, attribute, _convert<T,H>(val.UncheckedGet<H>()));
        _clearBinding(sceneObj,attribute);
        return true;
    } else {
        return false;
    }
}

void
ValueConverter::setAttribute(SceneObject* sceneObj, const Attribute* attribute, const pxr::VtValue& val)
{
    std::string rejection;
    if (!setAttribute(sceneObj, attribute, val, &rejection)) {
        Logger::error(sceneObj->getName(), '.', attribute->getName(), ": ", rejection);
    }
}

bool
ValueConverter::setAttribute(SceneObject* sceneObj, const Attribute* attribute, const pxr::VtValue& val,
                             std::string* rejection)
{
    const pxr::VtValue single = _unwrapSingleElement(attribute, val);
    if (!single.IsEmpty()) {
        return setAttribute(sceneObj, attribute, single, rejection);
    }
    switch(attribute->getType()) {
    case TYPE_BOOL:
        if (val.IsHolding<long>()) {
            sceneObj->set(AttributeKey<Bool>(*attribute), static_cast<bool>(val.UncheckedGet<long>()));
            return true;
        }
        if (_setAttributeRef<Bool, bool>(sceneObj, attribute, val)) return true;
        if (_setAttribute<Bool, int>(sceneObj, attribute, val)) return true; // used by show_specular by Houdini
        break;
    case TYPE_INT:
        if (attribute->isEnumerable()) {
            const std::string* key = nullptr;
            if (val.IsHolding<pxr::TfToken>()) {
                key = &(val.UncheckedGet<pxr::TfToken>().GetString());
            } else if (val.IsHolding<std::string>()) {
                key = &(val.UncheckedGet<std::string>());
            } else if (val.IsHolding<long>() || val.IsHolding<int>()) {
                // A number is the enum's value, not its position: several enums skip values.
                const int intVal = val.IsHolding<long>() ?
                                   static_cast<int>(val.UncheckedGet<long>()) :
                                   val.UncheckedGet<int>();
                for (auto it = attribute->beginEnumValues(); it != attribute->endEnumValues(); ++it) {
                    if (it->first == intVal) {
                        _set(sceneObj, attribute, it->first);
                        _clearBinding(sceneObj,attribute);
                        return true;
                    }
                }
                *rejection = "no choice has the value " + std::to_string(intVal);
                return false;
            } else {
                break; // go print normal error message
            }
            for (auto it = attribute->beginEnumValues(); it != attribute->endEnumValues(); ++it) {
                if (it->second == *key) {
                    _set(sceneObj, attribute, it->first);
                    _clearBinding(sceneObj,attribute);
                    return true;
                }
            }
            *rejection = "no choice is named '" + *key + "'";
            return false;
        } else  if (val.IsHolding<long>()) {
            sceneObj->set(AttributeKey<Int>(*attribute), static_cast<int>(val.UncheckedGet<long>()));
            return true;
        } else {
            if (_setAttributeRef<Int, int>(sceneObj, attribute, val)) return true;
        }
        break;
    case TYPE_LONG:
        if (_setAttributeRef<Long, long>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_FLOAT:
        if (val.IsHolding<int>()) {
            const float floatVal = static_cast<float>(val.UncheckedGet<int>());
            sceneObj->set(AttributeKey<Float>(*attribute), floatVal);
            return true;
        } else if (val.IsHolding<long>()) {
            const float floatVal = static_cast<float>(val.UncheckedGet<long>());
            sceneObj->set(AttributeKey<Float>(*attribute), floatVal);
            return true;
        } else {
            if (_setAttributeRef<Float, float>(sceneObj, attribute, val)) return true;
            if (_setAttribute<Float, double>(sceneObj, attribute, val)) return true;
            // handle incorrect types in Input bindings
            if (_setAttributeRef<Float, pxr::GfVec3f>(sceneObj, attribute, val)) return true;
        }
        break;
    case TYPE_DOUBLE:
        if (_setAttributeRef<Double, double>(sceneObj, attribute, val)) return true;
        if (_setAttribute<Double, float>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_STRING:
        if (val.IsHolding<pxr::SdfAssetPath>()) {
            // A path that does not resolve is kept as authored, for MoonRay to report.
            const pxr::SdfAssetPath& assetPath = val.UncheckedGet<pxr::SdfAssetPath>();
            const std::string& resolved = assetPath.GetResolvedPath();
            _set(sceneObj, attribute, resolved.empty() ? assetPath.GetAssetPath() : resolved);
            _clearBinding(sceneObj,attribute);
            return true;
        }
        if (_setAttributeRef<String, std::string>(sceneObj, attribute, val)) return true;
        if (_setAttributeRef<String, pxr::TfToken>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_RGB:
        if (_setAttributeRef<Rgb, pxr::GfVec3f>(sceneObj, attribute, val)) return true;
        if (_setAttributeRef<Rgb, pxr::GfVec4f>(sceneObj, attribute, val)) return true; // in seaside scene preview shaders
        break;
    case TYPE_RGBA:
        if (_setAttributeRef<Rgba, pxr::GfVec4f>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_VEC2F:
        if (_setAttributeRef<Vec2f, pxr::GfVec2f>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_VEC2D:
        if (_setAttributeRef<Vec2d, pxr::GfVec2d>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_VEC3F:
        if (_setAttributeRef<Vec3f, pxr::GfVec3f>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_VEC3D:
        if (_setAttributeRef<Vec3d, pxr::GfVec3d>(sceneObj, attribute, val)) return true;
        if (_setAttribute<Vec3d, pxr::GfVec3f>(sceneObj, attribute, val)) return true; // Sdf forces 3d attributes to be 3f
        break;
    case TYPE_VEC4F:
        if (_setAttributeRef<Vec4f, pxr::GfVec4f>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_VEC4D:
        if (_setAttributeRef<Vec4d, pxr::GfVec4d>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_MAT3F:
        if (_setAttributeRef<Mat3f, pxr::GfMatrix3f>(sceneObj, attribute, val)) return true;
        if (_setAttribute<Mat3f, pxr::GfMatrix3d>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_MAT3D:
        if (_setAttributeRef<Mat3d, pxr::GfMatrix3d>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_MAT4F:
        if (_setAttributeRef<Mat4f, pxr::GfMatrix4f>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_MAT4D:
        if (_setAttributeRef<Mat4d, pxr::GfMatrix4d>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_SCENE_OBJECT:
        // not supported yet
        break;
    case TYPE_BOOL_VECTOR:
        if (_setAttribute<BoolVector, pxr::VtArray<bool>>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_INT_VECTOR:
        if (_setAttribute<IntVector, pxr::VtArray<int>>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_LONG_VECTOR:
        if (_setAttribute<LongVector, pxr::VtArray<long>>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_FLOAT_VECTOR:
        if (_setAttribute<FloatVector, pxr::VtArray<float>>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_DOUBLE_VECTOR:
        if (_setAttribute<DoubleVector, pxr::VtArray<double>>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_STRING_VECTOR:
        if (_setAttribute<StringVector, pxr::VtArray<std::string>>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_RGB_VECTOR:
        if (_setAttribute<RgbVector, pxr::VtArray<pxr::GfVec3f>>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_RGBA_VECTOR:
        if (_setAttribute<RgbaVector, pxr::VtArray<pxr::GfVec4f>>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_VEC2F_VECTOR:
        if (_setAttribute<Vec2fVector, pxr::VtArray<pxr::GfVec2f>>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_VEC2D_VECTOR:
        if (_setAttribute<Vec2dVector, pxr::VtArray<pxr::GfVec2d>>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_VEC3F_VECTOR:
        if (_setAttribute<Vec3fVector, pxr::VtArray<pxr::GfVec3f>>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_VEC3D_VECTOR:
        if (_setAttribute<Vec3dVector, pxr::VtArray<pxr::GfVec3d>>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_VEC4F_VECTOR:
        if (_setAttribute<Vec4fVector, pxr::VtArray<pxr::GfVec4f>>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_VEC4D_VECTOR:
        if (_setAttribute<Vec4dVector, pxr::VtArray<pxr::GfVec4d>>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_MAT3F_VECTOR:
        if (_setAttribute<std::vector<Mat3f>, pxr::VtArray<pxr::GfMatrix3f>>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_MAT3D_VECTOR:
        if (_setAttribute<std::vector<Mat3d>, pxr::VtArray<pxr::GfMatrix3d>>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_MAT4F_VECTOR:
        if (_setAttribute<Mat4fVector, pxr::VtArray<pxr::GfMatrix4f>>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_MAT4D_VECTOR:
        if (_setAttribute<Mat4dVector, pxr::VtArray<pxr::GfMatrix4d>>(sceneObj, attribute, val)) return true;
        break;
    case TYPE_SCENE_OBJECT_VECTOR:
    case TYPE_SCENE_OBJECT_INDEXABLE:
        // not supported yet
        break;
    case TYPE_UNKNOWN:
        break;
    }
    *rejection = std::string("cannot convert ") + val.GetTypeName() + " to " + attributeTypeName(attribute->getType());
    return false;
}

void
ValueConverter::setDefault(SceneObject* sceneObj, const Attribute* attribute)
{
    sceneObj->resetToDefault(attribute);
    _clearBinding(sceneObj,attribute);
}

void _setUnit(SceneObject* sceneObj, const Attribute* attr)
{
     switch(attr->getType()) {
     case TYPE_BOOL:   _set(sceneObj, attr, true); break;
     case TYPE_INT:    _set(sceneObj, attr, 1); break;
     case TYPE_STRING: _set(sceneObj, attr, String("")); break;
     case TYPE_LONG:   _set(sceneObj, attr, (long)1); break;
     case TYPE_FLOAT:  _set(sceneObj, attr, 1.0f); break;
     case TYPE_DOUBLE: _set(sceneObj, attr, 1.0);  break;
     case TYPE_RGB:    _set(sceneObj, attr, Rgb(1,1,1)); break;
     case TYPE_RGBA:   _set(sceneObj, attr, Rgba(1,1,1,1)); break;
     case TYPE_VEC2F:  _set(sceneObj, attr, Vec2f(1,1)); break;
     case TYPE_VEC2D:  _set(sceneObj, attr, Vec2d(1,1)); break;
     case TYPE_VEC3F:  _set(sceneObj, attr, Vec3f(1,1,1)); break;
     case TYPE_VEC3D:  _set(sceneObj, attr, Vec3d(1,1,1));break;
     case TYPE_VEC4F:  _set(sceneObj, attr, Vec4f(1,1,1,1)); break;
     case TYPE_VEC4D:  _set(sceneObj, attr, Vec4d(1,1,1,1)); break;
     case TYPE_MAT3F:  _set(sceneObj, attr, Mat3f(1,0,0,0,1,0,0,0,1)); break;
     case TYPE_MAT3D:  _set(sceneObj, attr, Mat3d(1,0,0,0,1,0,0,0,1)); break;
     case TYPE_MAT4F:  _set(sceneObj, attr, Mat4f(1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1)); break;
     case TYPE_MAT4D:  _set(sceneObj, attr, Mat4d(1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1)); break;
     default:
         Logger::error("setUnit not implemented for ", attributeTypeName(attr->getType()));
         break;
     }
}

bool ValueConverter::setBinding(SceneObject* sceneObj, const Attribute* attr, SceneObject* binding)
{
    if (!attr->isBindable()) {
        return false;
    }
    _setUnit(sceneObj,attr);
    sceneObj->setBinding(attr->getName(),binding);
    return true;
}

}
