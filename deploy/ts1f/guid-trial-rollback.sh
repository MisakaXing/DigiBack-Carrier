#!/bin/sh
# Restore the original on-disk module after a single boot trial. Never unload it.
sleep 55
if [ -f /userdata/phaseone/guid-trial.pending ]; then
    cp /userdata/phaseone/backups/guid/firewire-ohci.ko /lib/modules/6.1.141/extra/firewire-ohci.ko &&
    rm -f /etc/modprobe.d/ts1f-guid-trial.conf &&
    mv /userdata/phaseone/guid-trial.pending /userdata/phaseone/guid-trial.restored
    sync
    logger -t phaseone-guid-trial 'Original on-disk OHCI module restored; current boot unchanged'
fi
