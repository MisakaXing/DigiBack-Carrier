//! A fresh, finite-shot Linux firewire-cdev transport.
//!
//! No camera commands, reset/recovery loops, C bridge, or implicit acquisition.
//! A control device and its receiver share an epoch: a reset invalidates both.
pub mod abi;
pub mod async_region;
pub mod calibration;
pub mod catalog;
pub mod connection;
pub mod camera;
pub mod event;
pub mod enhanced;
pub mod frame;
pub mod iso_stream;
pub mod mc_receiver;
pub mod protocol;
pub mod policy;
pub mod rom;
pub mod transport;
pub use async_region::{
    AsyncRegion, AsyncRegionConfig, AsyncRegionInfo, AsyncRequestRecord, AsyncResponseRecord,
    AsyncWrite,
};
pub use transport::{
    Device, DeviceInfo, IsoConfig, IsoReceiver, Packet, PacketBatch, QueueProgress,
    ReceiveSnapshot, ResourceAllocation, RxReady,
};
