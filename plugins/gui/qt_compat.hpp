#pragma once

#include <QMetaType>
#include <QPointF>
#include <QVariant>
#include <QtGlobal>

namespace radapter::gui {

// One source for Qt5 and Qt6: the differences that matter to the plugin live here.

inline int VariantTypeId(QVariant const& v)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return v.metaType().id();
#else
    return v.userType();
#endif
}

template<typename T>
inline bool VariantIs(QVariant const& v)
{
    return VariantTypeId(v) == qMetaTypeId<T>();
}

inline char const* VariantTypeName(QVariant const& v)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return v.metaType().name();
#else
    return v.typeName();
#endif
}

template<typename Event>
inline QPointF EventLocalPos(Event const* e)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return e->position();
#else
    return e->localPos();
#endif
}

template<typename Event>
inline QPointF WheelEventPos(Event const* e)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return e->position();
#else
    return e->posF();
#endif
}

}
