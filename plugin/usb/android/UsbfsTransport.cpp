#include "UsbfsTransport.h"

#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <ctime>



namespace t3k::usb::android {
namespace {

// USBDEVFS_GET_SPEED answers with the kernel's usb_device_speed.
constexpr int kSpeedFull = 2;
constexpr int kSpeedHigh = 3;

}  // namespace

UsbfsTransport::KernelUrb::KernelUrb(size_t packets) : capacity(packets) {
  const size_t bytes = sizeof(usbdevfs_urb) + packets * sizeof(usbdevfs_iso_packet_desc);
  storage = ::operator new(bytes);
  std::memset(storage, 0, bytes);
  urb = static_cast<usbdevfs_urb*>(storage);
}

UsbfsTransport::KernelUrb::~KernelUrb() { ::operator delete(storage); }

usbdevfs_iso_packet_desc* UsbfsTransport::KernelUrb::packets() {
  return reinterpret_cast<usbdevfs_iso_packet_desc*>(urb + 1);
}

UsbfsTransport::KernelUrb* UsbfsTransport::kernelFor(Urb* urb, bool create) {
  auto it = map_.find(urb);
  const size_t packets = std::max<size_t>(urb->packetLengths.size(), 1);
  if (it != map_.end() && (!create || it->second->capacity >= packets)) return it->second.get();
  if (!create) return nullptr;
  auto& slot = map_[urb];
  slot = std::make_unique<KernelUrb>(packets);
  return slot.get();
}

bool UsbfsTransport::submit(Urb* urb) {
  KernelUrb* k = kernelFor(urb, true);
  const size_t packets = urb->packetLengths.size();
  k->urb->type = USBDEVFS_URB_TYPE_ISO;
  k->urb->endpoint = urb->endpoint;
  // As soon as the endpoint's schedule allows: the next free period after
  // the URBs already queued.
  k->urb->flags = USBDEVFS_URB_ISO_ASAP;
  k->urb->buffer = urb->buffer.data();
  k->urb->buffer_length = static_cast<int>(urb->buffer.size());
  k->urb->number_of_packets = static_cast<int>(packets);
  k->urb->usercontext = urb;
  k->urb->status = 0;
  k->urb->actual_length = 0;
  usbdevfs_iso_packet_desc* desc = k->packets();
  for (size_t p = 0; p < packets; ++p) {
    desc[p].length = urb->packetLengths[p];
    desc[p].actual_length = 0;
    desc[p].status = 0;
  }
  return ::ioctl(fd_, USBDEVFS_SUBMITURB, k->urb) == 0;
}

Urb* UsbfsTransport::reap(int timeoutMs) {
  // usbfs marks the descriptor writable while a completed URB waits to be
  // reaped, so poll() sleeps until one does.
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  bool woken = false;
  for (;;) {
    usbdevfs_urb* k = nullptr;
    if (::ioctl(fd_, USBDEVFS_REAPURBNDELAY, &k) == 0 && k != nullptr) {
      Urb* urb = static_cast<Urb*>(k->usercontext);
      urb->status = k->status;
      const auto* desc = reinterpret_cast<const usbdevfs_iso_packet_desc*>(k + 1);
      const size_t packets =
          std::min(static_cast<size_t>(std::max(k->number_of_packets, 0)),
                   urb->packetActual.size());
      for (size_t p = 0; p < packets; ++p) {
        urb->packetActual[p] = desc[p].actual_length;
        urb->packetStatus[p] = static_cast<int32_t>(desc[p].status);
      }
      return urb;
    }
    if (errno != EAGAIN && errno != EWOULDBLOCK) {
      deviceGone_ = true;
      return nullptr;
    }
    const auto left = std::chrono::duration_cast<std::chrono::microseconds>(
        deadline - std::chrono::steady_clock::now());
    if (left.count() <= 0) return nullptr;
    // Woken with nothing to reap: wait a moment instead of spinning.
    if (woken) {
      timespec pause{0, 100 * 1000};
      nanosleep(&pause, nullptr);
    }
    pollfd waiting{fd_, POLLOUT, 0};
    const int ready = ::poll(&waiting, 1, static_cast<int>((left.count() + 999) / 1000));
    woken = ready > 0;
    if (ready > 0 && (waiting.revents & POLLOUT) == 0) {
      // Unplugged with nothing left to reap.
      deviceGone_ = true;
      return nullptr;
    }
  }
}

void UsbfsTransport::discard(Urb* urb) {
  KernelUrb* k = kernelFor(urb, false);
  if (k == nullptr) return;
  ::ioctl(fd_, USBDEVFS_DISCARDURB, k->urb);
}

bool UsbfsTransport::control(const CtrlRequest& request, std::vector<uint8_t>& response) {
  uint8_t buffer[256] = {};
  const size_t length = std::min<size_t>(request.wLength, sizeof(buffer));
  const bool in = (request.bmRequestType & 0x80) != 0;
  if (!in) std::memcpy(buffer, request.data, std::min(length, sizeof(request.data)));

  usbdevfs_ctrltransfer transfer{};
  transfer.bRequestType = request.bmRequestType;
  transfer.bRequest = request.bRequest;
  transfer.wValue = request.wValue;
  transfer.wIndex = request.wIndex;
  transfer.wLength = static_cast<uint16_t>(length);
  transfer.timeout = 1000;
  transfer.data = buffer;
  const int n = ::ioctl(fd_, USBDEVFS_CONTROL, &transfer);
  if (n < 0) {
    response.clear();
    return false;
  }
  response.assign(buffer, buffer + (in ? std::min<size_t>(static_cast<size_t>(n), length) : 0));
  return true;
}

bool UsbfsTransport::setInterface(int interfaceNumber, int altSetting) {
  usbdevfs_setinterface set{};
  set.interface = static_cast<unsigned int>(interfaceNumber);
  set.altsetting = static_cast<unsigned int>(altSetting);
  return ::ioctl(fd_, USBDEVFS_SETINTERFACE, &set) == 0;
}

bool UsbfsTransport::speed(UsbSpeed& speed) const {
  const int kernelSpeed = ::ioctl(fd_, USBDEVFS_GET_SPEED, nullptr);
  if (kernelSpeed < kSpeedFull) return false;  // an error, unknown or low speed
  speed = kernelSpeed >= kSpeedHigh ? UsbSpeed::high : UsbSpeed::full;
  return true;
}

bool UsbfsTransport::claim(int interfaceNumber) {
  usbdevfs_disconnect_claim request{};
  request.interface = static_cast<unsigned int>(interfaceNumber);
  return ::ioctl(fd_, USBDEVFS_DISCONNECT_CLAIM, &request) == 0;
}

void UsbfsTransport::unbind(int interfaceNumber) {
  usbdevfs_ioctl request{};
  request.ifno = interfaceNumber;
  request.ioctl_code = USBDEVFS_DISCONNECT;
  ::ioctl(fd_, USBDEVFS_IOCTL, &request);
}

void UsbfsTransport::bind(int interfaceNumber) {
  usbdevfs_ioctl request{};
  request.ifno = interfaceNumber;
  request.ioctl_code = USBDEVFS_CONNECT;
  ::ioctl(fd_, USBDEVFS_IOCTL, &request);
}

bool UsbfsTransport::hasDriver(int interfaceNumber) const {
  usbdevfs_getdriver query{};
  query.interface = static_cast<unsigned int>(interfaceNumber);
  return ::ioctl(fd_, USBDEVFS_GETDRIVER, &query) == 0;
}

void returnAudioToKernel(UsbfsTransport& transport, const ConfigTree& tree) {
  for (int interface : tree.audioInterfaces()) transport.unbind(interface);
  for (int interface : tree.audioInterfaces(/*controlOnly=*/true)) transport.bind(interface);
}

}  // namespace t3k::usb::android
