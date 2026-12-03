/*
    SPDX-FileCopyrightText: 2014 Martin Gräßlin <mgraesslin@kde.org>

    SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL
*/
#include "clientconnection.h"
#include "display.h"
#include "keyboard_p.h"
#include "seat.h"
#include "seat_p.h"
#include "surface.h"
#include "utils/common.h"
// Qt
#include <QList>

#include <algorithm>
#include <unistd.h>

namespace KWin
{

KeyboardInterfacePrivate::KeyboardInterfacePrivate(SeatInterface *s)
    : seat(s)
{
}

void KeyboardInterfacePrivate::keyboard_release(Resource *resource)
{
    wl_resource_destroy(resource->handle);
}

void KeyboardInterfacePrivate::keyboard_bind_resource(Resource *resource)
{
    sendRepeatInfo(resource);
    if (!keymap.isNull()) {
        sendKeymap(resource);
    }

    for (const Receiver &receiver : std::as_const(receivers)) {
        if (!receiver.surface || receiver.surface->client()->client() != resource->client()) {
            continue;
        }
        const QByteArray keysData = QByteArray::fromRawData(reinterpret_cast<const char *>(pressedKeys.data()), sizeof(quint32) * pressedKeys.count());
        const quint32 serial = seat->display()->nextSerial();

        send_enter(resource->handle, serial, receiver.surface->resource(), keysData);
        send_modifiers(resource->handle, serial, modifiers.depressed, modifiers.latched, modifiers.locked, modifiers.group);
    }
}

SurfaceInterface *KeyboardInterfacePrivate::primarySurface() const
{
    return receivers.isEmpty() ? nullptr : receivers.last().surface.data();
}

bool KeyboardInterfacePrivate::isReceiver(SurfaceInterface *surface) const
{
    return std::ranges::any_of(receivers, [surface](const Receiver &receiver) {
        return receiver.surface == surface;
    });
}

void KeyboardInterfacePrivate::removeReceiver(SurfaceInterface *surface, quint32 serial)
{
    for (auto it = receivers.begin(); it != receivers.end(); ++it) {
        if (it->surface == surface) {
            QObject::disconnect(it->destroyConnection);
            sendLeave(surface, serial);
            receivers.erase(it);
            return;
        }
    }
}

QList<KeyboardInterfacePrivate::Resource *> KeyboardInterfacePrivate::keyboardsForClient(ClientConnection *client) const
{
    return resourceMap().values(client->client());
}

void KeyboardInterfacePrivate::sendLeave(SurfaceInterface *surface, quint32 serial)
{
    const QList<Resource *> keyboards = keyboardsForClient(surface->client());
    for (Resource *keyboardResource : keyboards) {
        send_leave(keyboardResource->handle, serial, surface->resource());
    }
}

void KeyboardInterfacePrivate::sendEnter(SurfaceInterface *surface, quint32 serial)
{
    QByteArray data = QByteArray::fromRawData(reinterpret_cast<const char *>(pressedKeys.constData()), sizeof(quint32) * pressedKeys.size());

    const QList<Resource *> keyboards = keyboardsForClient(surface->client());
    for (Resource *keyboardResource : keyboards) {
        send_enter(keyboardResource->handle, serial, surface->resource(), data);
    }
}

void KeyboardInterfacePrivate::sendRepeatInfo(Resource *resource)
{
    if (resource->version() < WL_KEYBOARD_REPEAT_INFO_SINCE_VERSION) {
        return;
    }

    qint32 effectiveRate = keyRepeat.charactersPerSecond;
    if (resource->version() >= WL_KEYBOARD_KEY_STATE_REPEATED_SINCE_VERSION) {
        effectiveRate = 0;
    }

    send_repeat_info(resource->handle, effectiveRate, keyRepeat.delay);
}

void KeyboardInterfacePrivate::sendKeymap(Resource *resource)
{
    // From version 7 on, keymaps must be mapped privately, so that
    // we can seal the fd and reuse it between clients.
    if (resource->version() >= 7 && sharedKeymapFile.effectiveFlags().testFlag(RamFile::Flag::SealWrite)) {
        send_keymap(resource->handle, keymap_format::keymap_format_xkb_v1, sharedKeymapFile.fd(), sharedKeymapFile.size());
        // otherwise give each client its own unsealed copy.
    } else {
        RamFile keymapFile("kwin-xkb-keymap", keymap.constData(), keymap.size() + 1); // Include QByteArray null-terminator.
        send_keymap(resource->handle, keymap_format::keymap_format_xkb_v1, keymapFile.fd(), keymapFile.size());
    }
}

void KeyboardInterface::setKeymap(const QByteArray &content)
{
    if (content.isNull()) {
        return;
    }

    d->keymap = content;
    // +1 to include QByteArray null terminator.
    d->sharedKeymapFile = RamFile("kwin-xkb-keymap-shared", content.constData(), content.size() + 1, RamFile::Flag::SealWrite);

    const auto keyboardResources = d->resourceMap();
    for (KeyboardInterfacePrivate::Resource *resource : keyboardResources) {
        d->sendKeymap(resource);
    }
}

void KeyboardInterfacePrivate::sendModifiers(SurfaceInterface *surface, quint32 depressed, quint32 latched, quint32 locked, quint32 group, quint32 serial)
{
    const QList<Resource *> keyboards = keyboardsForClient(surface->client());
    for (Resource *keyboardResource : keyboards) {
        send_modifiers(keyboardResource->handle, serial, depressed, latched, locked, group);
    }
}

bool KeyboardInterfacePrivate::updateKey(quint32 key, KeyboardKeyState state)
{
    switch (state) {
    case KeyboardKeyState::Pressed:
        if (pressedKeys.contains(key)) {
            return false;
        }
        pressedKeys.append(key);
        return true;
    case KeyboardKeyState::Released:
        return pressedKeys.removeOne(key);
    case KeyboardKeyState::Repeated:
        // Treat repeated similarily as pressed, but always forward it.
        // Things like input method may filter away initial press.
        if (!pressedKeys.contains(key)) {
            pressedKeys.append(key);
        }
        return true;
    }

    Q_UNREACHABLE();
}

KeyboardInterface::KeyboardInterface(SeatInterface *seat)
    : d(new KeyboardInterfacePrivate(seat))
{
}

KeyboardInterface::~KeyboardInterface() = default;

void KeyboardInterfacePrivate::sendModifiers(SurfaceInterface *surface)
{
    sendModifiers(surface, modifiers.depressed, modifiers.latched, modifiers.locked, modifiers.group, modifiers.serial);
}

void KeyboardInterface::setFocusedSurface(SurfaceInterface *surface, const QList<quint32> &keys, quint32 serial)
{
    setReceivers(surface ? QList<SurfaceInterface *>{surface} : QList<SurfaceInterface *>{}, keys, serial);
}

void KeyboardInterface::setReceivers(const QList<SurfaceInterface *> &receivers, const QList<quint32> &keys, quint32 serial)
{
    if (receivers == this->receivers()) {
        // Like before overlays: refocusing the same surface keeps the tracked key state.
        return;
    }

    for (int i = d->receivers.size() - 1; i >= 0; --i) {
        SurfaceInterface *surface = d->receivers[i].surface;
        if (!surface) {
            d->receivers.removeAt(i);
        } else if (!receivers.contains(surface)) {
            d->removeReceiver(surface, serial);
        }
    }

    d->pressedKeys = keys;

    QList<KeyboardInterfacePrivate::Receiver> ordered;
    bool serialUsed = false;
    for (auto it = receivers.crbegin(); it != receivers.crend(); ++it) {
        SurfaceInterface *surface = *it;
        auto existing = std::ranges::find_if(d->receivers, [surface](const KeyboardInterfacePrivate::Receiver &receiver) {
            return receiver.surface == surface;
        });
        if (existing != d->receivers.end()) {
            ordered.prepend(*existing);
            continue;
        }

        KeyboardInterfacePrivate::Receiver receiver;
        receiver.surface = surface;
        receiver.destroyConnection = connect(surface, &SurfaceInterface::aboutToBeDestroyed, this, [this, surface] {
            d->removeReceiver(surface, d->seat->display()->nextSerial());
        });
        const quint32 enterSerial = serialUsed ? d->seat->display()->nextSerial() : serial;
        serialUsed = true;
        d->sendEnter(surface, enterSerial);
        d->sendModifiers(surface);
        ordered.prepend(receiver);
    }
    d->receivers = ordered;
}

void KeyboardInterface::setModifierFocusSurfaces(const QList<SurfaceInterface *> &surfaces)
{
    QList<QPointer<SurfaceInterface>> added;
    for (SurfaceInterface *surface : surfaces) {
        if (!d->modifierFocusSurfaces.contains(surface)) {
            added.append(surface);
        }
    }
    d->modifierFocusSurfaces.clear();
    for (SurfaceInterface *surface : surfaces) {
        d->modifierFocusSurfaces.append(surface);
    }
    for (const auto &surface : std::as_const(added)) {
        if (surface && !d->isReceiver(surface)) {
            d->modifiers.serial = d->seat->display()->nextSerial();
            d->sendModifiers(surface);
        }
    }
}

void KeyboardInterface::sendKey(quint32 key, KeyboardKeyState state, ClientConnection *client, uint32_t serial)
{
    quint32 waylandState = WL_KEYBOARD_KEY_STATE_PRESSED;
    switch (state) {
    case KeyboardKeyState::Pressed:
        waylandState = WL_KEYBOARD_KEY_STATE_PRESSED;
        break;
    case KeyboardKeyState::Released:
        waylandState = WL_KEYBOARD_KEY_STATE_RELEASED;
        break;
    case KeyboardKeyState::Repeated:
        waylandState = WL_KEYBOARD_KEY_STATE_REPEATED;
        break;
    }

    const QList<KeyboardInterfacePrivate::Resource *> keyboards = d->keyboardsForClient(client);
    for (KeyboardInterfacePrivate::Resource *keyboardResource : keyboards) {
        if (keyboardResource->version() < WL_KEYBOARD_KEY_STATE_REPEATED_SINCE_VERSION && state == KeyboardKeyState::Repeated) {
            continue;
        }
        d->send_key(keyboardResource->handle, serial, d->seat->timestamp().count(), key, waylandState);
    }
}

void KeyboardInterface::sendKey(quint32 key, KeyboardKeyState state, uint32_t serial)
{
    if (d->receivers.isEmpty()) {
        return;
    }

    if (!d->updateKey(key, state)) {
        return;
    }

    const auto receivers = d->receivers;
    for (const auto &receiver : receivers) {
        if (receiver.surface) {
            sendKey(key, state, receiver.surface->client(), serial);
        }
    }
}

void KeyboardInterface::sendModifiers(quint32 depressed, quint32 latched, quint32 locked, quint32 group)
{
    bool changed = false;
    if (d->modifiers.depressed != depressed) {
        d->modifiers.depressed = depressed;
        changed = true;
    }
    if (d->modifiers.latched != latched) {
        d->modifiers.latched = latched;
        changed = true;
    }
    if (d->modifiers.locked != locked) {
        d->modifiers.locked = locked;
        changed = true;
    }
    if (d->modifiers.group != group) {
        d->modifiers.group = group;
        changed = true;
    }
    if (!changed) {
        return;
    }

    for (const auto &receiver : std::as_const(d->receivers)) {
        if (receiver.surface) {
            d->modifiers.serial = d->seat->display()->nextSerial();
            d->sendModifiers(receiver.surface, depressed, latched, locked, group, d->modifiers.serial);
        }
    }
    for (const auto &surface : std::as_const(d->modifierFocusSurfaces)) {
        if (surface && !d->isReceiver(surface)) {
            d->modifiers.serial = d->seat->display()->nextSerial();
            d->sendModifiers(surface, depressed, latched, locked, group, d->modifiers.serial);
        }
    }
}

void KeyboardInterface::sendModifiers(quint32 depressed, quint32 latched, quint32 locked, quint32 group, ClientConnection *client)
{
    const QList<KeyboardInterfacePrivate::Resource *> keyboards = d->keyboardsForClient(client);
    const quint32 serial = d->seat->display()->nextSerial();
    for (KeyboardInterfacePrivate::Resource *keyboardResource : keyboards) {
        d->send_modifiers(keyboardResource->handle, serial, depressed, latched, locked, group);
    }
}

void KeyboardInterface::setRepeatInfo(qint32 charactersPerSecond, qint32 delay)
{
    d->keyRepeat.charactersPerSecond = std::max(charactersPerSecond, 0);
    d->keyRepeat.delay = std::max(delay, 0);
    const auto keyboards = d->resourceMap();
    for (KeyboardInterfacePrivate::Resource *keyboardResource : keyboards) {
        d->sendRepeatInfo(keyboardResource);
    }
}

SurfaceInterface *KeyboardInterface::focusedSurface() const
{
    return d->primarySurface();
}

QList<SurfaceInterface *> KeyboardInterface::receivers() const
{
    QList<SurfaceInterface *> surfaces;
    for (const auto &receiver : std::as_const(d->receivers)) {
        if (receiver.surface) {
            surfaces.append(receiver.surface);
        }
    }
    return surfaces;
}

qint32 KeyboardInterface::keyRepeatDelay() const
{
    return d->keyRepeat.delay;
}

qint32 KeyboardInterface::keyRepeatRate() const
{
    return d->keyRepeat.charactersPerSecond;
}

bool KeyboardInterface::clientUseCompositorRepetition(ClientConnection *client) const
{
    return std::ranges::any_of(d->keyboardsForClient(client), [](KeyboardInterfacePrivate::Resource *keyboardResource) {
        return keyboardResource->version() >= WL_KEYBOARD_KEY_STATE_REPEATED_SINCE_VERSION;
    });
}

}

#include "moc_keyboard.cpp"
