// When a native self-test may click an item: only once it has stopped moving.
#pragma once
#include <QMetaObject>
#include <QObject>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>

class SettledItem {
public:
    // True once a frame has been drawn with the item where it was at the last
    // call. A layout still to run, or a menu still opening, moves the item
    // after its place is read, and a click sent there reaches nothing.
    bool operator()(QQuickWindow *window, QQuickItem *item) {
        // A window that is not on screen draws no frames to wait for.
        if (!window->isExposed()) return true;
        const auto place = item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
        if (item == m_item && place == m_place) {
            if (!m_drawn) return false;
            m_item.clear(); return true;
        }
        m_item = item; m_place = place; m_drawn = false;
        QObject::disconnect(m_frame);
        // The render thread reports the frame; the queued call returns here.
        m_frame = QObject::connect(window, &QQuickWindow::frameSwapped, &m_context, [this] { m_drawn = true; }, Qt::QueuedConnection);
        window->update();
        return false;
    }
private:
    QObject m_context;
    QPointer<QQuickItem> m_item;
    QRectF m_place;
    bool m_drawn = false;
    QMetaObject::Connection m_frame;
};
