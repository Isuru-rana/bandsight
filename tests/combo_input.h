// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A person at a dropdown, as events through Qt's own code. Emitting the combo's
// signals by hand once hid that a real pick no longer opened the window.
#include <QAbstractItemView>
#include <QApplication>
#include <QComboBox>
#include <QKeyEvent>
#include <QWheelEvent>

inline void press(QWidget* w, int key) {
    QKeyEvent down(QEvent::KeyPress, key, Qt::NoModifier);
    QApplication::sendEvent(w, &down);
    QKeyEvent up(QEvent::KeyRelease, key, Qt::NoModifier);
    QApplication::sendEvent(w, &up);
}

// Opens the list, goes to its last entry and picks it.
inline void pick_last(QComboBox* box) {
    box->showPopup();
    QApplication::processEvents();
    box->view()->setCurrentIndex(box->model()->index(box->count() - 1, 0));
    press(box->view(), Qt::Key_Return);
    QApplication::processEvents();
}

// One notch of the wheel over the closed dropdown, towards the end.
inline void wheel_down(QComboBox* box) {
    const QPointF at(box->rect().center());
    QWheelEvent e(at, box->mapToGlobal(at), QPoint(), QPoint(0, -120), Qt::NoButton, Qt::NoModifier,
                  Qt::NoScrollPhase, false);
    QApplication::sendEvent(box, &e);
}
