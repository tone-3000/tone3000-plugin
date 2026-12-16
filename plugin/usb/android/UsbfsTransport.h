#pragma once

// The Linux usbfs side of the driver core: isochronous URBs and control
// transfers as ioctls on the device's file descriptor. It lives outside the
// core so the core builds on any host; only Android compiles it.
//
// The descriptor comes from Android's UsbDeviceConnection and stays the
// caller's to close.
//
// An interface has one driver at a time: the kernel's (snd-usb-audio,
// which Android's own audio stack plays through) or this process. claim()
// takes one; returnAudioToKernel() gives a device's audio back.

#include <linux/usbdevice_fs.h>

#include <map>
#include <memory>
#include <vector>

#include "StreamPlan.h"
#include "UacDescriptors.h"
#include "UsbAudioStream.h"

namespace t3k::usb::android {

class UsbfsTransport : public UrbTransport, public ControlPort {
 public:
  explicit UsbfsTransport(int fd) : fd_(fd) {}

  bool submit(Urb* urb) override;
  Urb* reap(int timeoutMs) override;
  void discard(Urb* urb) override;
  bool deviceGone() const override { return deviceGone_; }

  bool control(const CtrlRequest& request, std::vector<uint8_t>& response) override;
  bool setInterface(int interfaceNumber, int altSetting) override;

  /** The bus speed the device runs at, or false where the kernel does not
      say (the ioctl dates from Linux 4.13). */
  bool speed(UsbSpeed& speed) const;

  /** Take an interface from whichever driver has it. */
  bool claim(int interfaceNumber);
  /** Unbind an interface from its driver, this process included. */
  void unbind(int interfaceNumber);
  /** Have the kernel find a driver for an interface that has none. */
  void bind(int interfaceNumber);
  /** Whether any driver is bound to an interface (this process's claim
      counts as one). */
  bool hasDriver(int interfaceNumber) const;

 private:
  // usbdevfs_urb ends in a flexible array: the packet descriptors sit in
  // the same block, right after it.
  struct KernelUrb {
    explicit KernelUrb(size_t packets);
    ~KernelUrb();
    usbdevfs_iso_packet_desc* packets();
    void* storage = nullptr;
    usbdevfs_urb* urb = nullptr;
    size_t capacity = 0;
  };

  KernelUrb* kernelFor(Urb* urb, bool create);

  int fd_;
  bool deviceGone_ = false;
  std::map<Urb*, std::unique_ptr<KernelUrb>> map_;
};

/** Give a device's audio interfaces back to the kernel's audio driver.

    That driver runs all of a device's audio interfaces as one sound card,
    binds through the AudioControl interfaces, and will not start a card
    while it still holds an interface of the device's last one. So the
    device goes back whole: every audio interface unbound, then the control
    interfaces bound. */
void returnAudioToKernel(UsbfsTransport& transport, const ConfigTree& tree);

}  // namespace t3k::usb::android
