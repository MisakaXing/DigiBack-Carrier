#[cfg(unix)]
#[test]
fn sigint_and_sigterm_set_cancellation_without_terminating_process() {
    use phaseone::capture::{install_signal_handlers, CANCELLED};
    use std::sync::atomic::Ordering;
    install_signal_handlers();
    for signal in [libc::SIGINT, libc::SIGTERM] {
        CANCELLED.store(false, Ordering::Relaxed);
        assert_eq!(unsafe { libc::raise(signal) }, 0);
        assert!(CANCELLED.load(Ordering::Relaxed));
    }
    CANCELLED.store(false, Ordering::Relaxed);
}
