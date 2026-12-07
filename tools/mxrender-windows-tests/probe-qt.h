#pragma once

#if defined(MXR_PROBE_QT)
#include <QtCore/qcompilerdetection.h>
// Qt 5.13 names checked iterators removed from the Visual Studio 2026 STL.
#if defined(_MSC_VER) && _MSC_VER >= 1950
#undef QT_MAKE_CHECKED_ARRAY_ITERATOR
#undef QT_MAKE_UNCHECKED_ARRAY_ITERATOR
#define QT_MAKE_CHECKED_ARRAY_ITERATOR(pointer, size) (pointer)
#define QT_MAKE_UNCHECKED_ARRAY_ITERATOR(pointer) (pointer)
#endif
#include <QApplication>
#include <QTimer>
#include <QWidget>
#endif
