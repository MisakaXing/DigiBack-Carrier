#!/usr/bin/env python3
"""Parse offline PPB role-audit dmesg logs; preserve observations, infer no DMA fault.

Usage: python3 tools/inspect-ppb-role-audit.py dmesg.log --output report.json
       python3 tools/inspect-ppb-role-audit.py --self-test
"""
import argparse
import json
from pathlib import Path
import re


PREFIXES = (
    'PPBROLEDMA', 'PPBROLEINIT', 'PPBROLESTAT', 'PPBROLEEVENT',
    'PPBROLEHIGH', 'PPBROLESAMPLE', 'PPBROLEDESC', 'PPBROLE',
)
PREFIX_RE = re.compile(r'\b(' + '|'.join(PREFIXES) + r')(?=\s|$)')
FIELD_RE = re.compile(r'\b([A-Za-z_][A-Za-z_0-9]*)=([^\s]+)')
TIME_RE = re.compile(r'\[\s*(\d+(?:\.\d+)?)\s*\]')
ANSI_RE = re.compile(r'\x1b\[[0-?]*[ -/]*[@-~]')
HEX_FIELDS = {
    'mask', 'coherent_mask', 'bus_limit', 'bus_options', 'hardware_guid',
    'control', 'status_high_or', 'event', 'status', 'high', 'data', 'branch',
    'coherent_dma',
}
TEXT_FIELDS = {'stage', 'role', 'unavailable', 'bus_header_memory'}


def parse_fields(raw):
    values = {}
    for key, value in raw.items():
        try:
            values[key] = value if key in TEXT_FIELDS else int(
                value, 16 if key in HEX_FIELDS else 10)
        except ValueError:
            values[key] = value
    return values


def descriptor_consistent(values):
    """A narrow observed pattern, not a verdict on DMA or real pixel content."""
    status = values.get('status')
    return (values.get('role') == 'payload' and values.get('event') == 0x11
            and isinstance(status, int) and status & 31 == 0x11
            and values.get('req') == 4096 and values.get('res') == 0)


def parse_text(text, source='<text>'):
    result = {
        'schema_version': 1,
        'source': source,
        'scope': 'offline kernel observations; no camera, UART or driver operations',
        'interpretation_limits': [
            'Header status zero and aggregate nonzero residual are not classified as DMA errors.',
            'Events retain their observed numeric/raw values; no event fault names are inferred.',
            'consistent_with_full_payload_completion describes only the observed payload event/request/residual pattern; it does not prove physical payload, valid pixels or CCD activation.',
            'Slot is callback completion ordinal, not camera sequence; ordering is input log order.',
            'No deduplication: repeated log fragments remain repeated observations.',
        ],
        'probe_events': [], 'reports': [], 'orphan_events': [],
    }
    current = {}
    sample_maps = {}

    def new_report(event):
        report = {
            'report_index': len(result['reports']) + 1,
            'device': event['device'], 'first_line': event['line_number'],
            'first_timestamp': event['timestamp'], 'classification': 'incomplete',
            'dma_info': [], 'summary': None, 'role_statistics': [],
            'event_counts': [], 'high_bit_counts': [], 'samples': [], 'events': [],
        }
        result['reports'].append(report)
        current[event['device']] = report
        sample_maps[report['report_index']] = {}
        return report

    for line_number, original in enumerate(text.splitlines(), 1):
        line = ANSI_RE.sub('', original)
        match = PREFIX_RE.search(line)
        if not match:
            continue
        prefix = match.group(1)
        raw = dict(FIELD_RE.findall(line[match.end():]))
        time_match = TIME_RE.search(line[:match.start()])
        device_match = re.search(r'firewire_ohci\s+(\S+?):\s*$', line[:match.start()])
        event = {
            'prefix': prefix, 'line_number': line_number,
            'timestamp': time_match.group(1) if time_match else None,
            'device': device_match.group(1) if device_match else 'unspecified',
            'raw_fields': raw, 'values': parse_fields(raw), 'raw_line': original,
        }
        values = event['values']
        if prefix == 'PPBROLEINIT' or (
                prefix == 'PPBROLEDMA' and values.get('stage') != 'inactive-stop'):
            result['probe_events'].append(event)
            continue
        if prefix == 'PPBROLEDMA':
            report = new_report(event)
        elif prefix == 'PPBROLE':
            report = current.get(event['device'])
            if report is None or report['summary'] is not None:
                report = new_report(event)
        else:
            report = current.get(event['device'])
            if report is None:
                result['orphan_events'].append(event)
                continue
        report['events'].append(event)
        if prefix == 'PPBROLEDMA':
            report['dma_info'].append(event)
        elif prefix == 'PPBROLE':
            report['summary'] = event
            packets = values.get('packets')
            if 'unavailable' in values:
                report['classification'] = 'audit_unavailable'
            elif packets == 0:
                report['classification'] = 'empty'
            elif isinstance(packets, int) and packets > 0:
                report['classification'] = 'capture_observation'
        elif prefix == 'PPBROLESTAT':
            report['role_statistics'].append(event)
        elif prefix == 'PPBROLEEVENT':
            report['event_counts'].append(event)
        elif prefix == 'PPBROLEHIGH':
            report['high_bit_counts'].append(event)
        elif prefix in ('PPBROLESAMPLE', 'PPBROLEDESC'):
            slot = values.get('slot')
            samples = sample_maps[report['report_index']]
            sample = samples.get(slot)
            if sample is None or (prefix == 'PPBROLESAMPLE' and sample['sample_event'] is not None):
                sample = {'slot': slot, 'sample_event': None, 'descriptor_events': []}
                report['samples'].append(sample)
                samples[slot] = sample
            if prefix == 'PPBROLESAMPLE':
                sample['sample_event'] = event
            else:
                event['consistent_with_full_payload_completion'] = descriptor_consistent(values)
                sample['descriptor_events'].append(event)

    for report in result['reports']:
        for sample in report['samples']:
            observed = sample['descriptor_events']
            payload = [e for e in observed if e['values'].get('role') == 'payload']
            metadata = sample['sample_event']
            fields = metadata['values'] if metadata else {}
            total, captured = fields.get('descriptors'), fields.get('captured')
            truncated = (isinstance(total, int) and isinstance(captured, int) and total > captured)
            record_count_matches = (isinstance(captured, int) and captured == len(observed))
            consistent = (bool(payload) and not truncated and record_count_matches
                          and all(e['consistent_with_full_payload_completion'] for e in payload))
            sample['snapshot_truncated'] = truncated
            sample['descriptor_record_count_matches_sample'] = record_count_matches
            sample['payload_completion_observation'] = (
                'consistent_with_full_payload_completion' if consistent else 'unclassified')
            sample['pixel_content_verified'] = False
    return result


def self_test():
    log = '''[ 1.000000] firewire_ohci 0000:01:00.0: PPBROLEDMA stage=probe mask_present=1 mask=00000000ffffffff coherent_mask=00000000ffffffff bus_limit=000000007fffffff coherent=0 ops_present=0 ops_bypass=0
[ 1.100000] firewire_ohci 0000:01:00.0: PPBROLEINIT bus_options=f00da002 max_receive=10 link_speed=2 hardware_guid=0000000000000000
[ 2.000000] firewire_ohci 0000:01:00.0: PPBROLEDMA stage=inactive-stop mask=ffffffff coherent=0
[ 2.000100] firewire_ohci 0000:01:00.0: PPBROLE packets=0 capacity_ne_wire=0 completed_lt_wire=0 control=40000000 sample_limit=6 descriptor_limit=18
[ 2.000200] firewire_ohci 0000:01:00.0: PPBROLESTAT role=header descriptors=0 status_zero=0 residual_nonzero=0
[ 3.000000] firewire_ohci 0000:01:00.0: PPBROLE packets=0 capacity_ne_wire=0 completed_lt_wire=0 control=40000000
[ 4.000000] firewire_ohci 0000:01:00.0: PPBROLEDMA stage=inactive-stop mask=ffffffff coherent=0
[ 4.000100] firewire_ohci 0000:01:00.0: PPBROLE packets=11089 capacity_ne_wire=0 completed_lt_wire=0 control=40000051
[ 4.000200] firewire_ohci 0000:01:00.0: PPBROLESTAT role=header descriptors=11089 status_zero=11089 residual_nonzero=11089 residual_gt_request=0 structural_req_mismatch=0 req_bytes=88712 res_bytes=88712 status_high_or=0000
[ 4.000300] firewire_ohci 0000:01:00.0: PPBROLEEVENT role=header event=00 descriptors=11089
[ 4.000400] firewire_ohci 0000:01:00.0: PPBROLEEVENT role=payload event=11 descriptors=11089
[ 4.000500] firewire_ohci 0000:01:00.0: PPBROLEHIGH role=payload bit=15 descriptors=11089
[ 4.000600] firewire_ohci 0000:01:00.0: PPBROLESAMPLE slot=0 wire_length=4096 descriptors=2 captured=2 bus_header_memory=a1b2c3d4e5f60718
[ 4.000700] firewire_ohci 0000:01:00.0: PPBROLEDESC slot=0 index=0 role=header control=2800 req=8 res=8 status=0000 event=00 high=0000 data=00001234 branch=00000000 coherent_known=1 coherent_dma=0x123456780000
[ 4.000800] firewire_ohci 0000:01:00.0: PPBROLEDESC slot=0 index=1 role=payload control=383c req=4096 res=0 status=8011 event=11 high=8000 data=12345000 branch=00005678 coherent_known=1 coherent_dma=0x123456780010
[ 4.000900] firewire_ohci 0000:01:00.0: PPBROLEDESC slot=1 index=1 role=payload control=383c req=4096 res=1 status=8062 event=02 high=8060 data=12346000 branch=00000000 coherent_known=0 coherent_dma=0x000000000000
[ 4.001000] firewire_ohci 0000:01:00.0: PPBROLESAMPLE slot=1 wire_length=4096 descriptors=20 captured=1 bus_header_memory=0000000000000000
'''
    result = parse_text(log)
    assert len(result['probe_events']) == 2 and len(result['reports']) == 3
    assert [r['classification'] for r in result['reports']] == ['empty', 'empty', 'capture_observation']
    assert [r['first_timestamp'] for r in result['reports']] == ['2.000000', '3.000000', '4.000000']
    assert result['probe_events'][1]['values']['hardware_guid'] == 0
    assert result['probe_events'][1]['raw_fields']['bus_options'] == 'f00da002'
    report = result['reports'][2]
    assert report['role_statistics'][0]['values']['residual_nonzero'] == 11089
    assert report['event_counts'][0]['values']['event'] == 0
    assert report['event_counts'][1]['values']['event'] == 17
    first, second = report['samples']
    assert first['payload_completion_observation'] == 'consistent_with_full_payload_completion'
    header, payload = first['descriptor_events']
    assert header['values']['status'] == 0 and header['values']['res'] == 8
    assert not header['consistent_with_full_payload_completion']
    assert payload['values']['status'] == 0x8011 and payload['raw_fields']['status'] == '8011'
    assert payload['values']['coherent_dma'] == 0x123456780010
    assert first['pixel_content_verified'] is False
    assert second['snapshot_truncated'] and second['payload_completion_observation'] == 'unclassified'
    assert second['descriptor_events'][0]['values']['status'] == 0x8062
    assert 'dma_error' not in json.dumps(result)
    # Missing prefix history stays orphaned; unavailable is a separate STOP group.
    partial = parse_text('PPBROLESTAT role=header status_zero=1\n'
                         'PPBROLEDMA stage=inactive-stop mask=0\n'
                         'PPBROLE unavailable=allocation control=00000000\n')
    assert len(partial['orphan_events']) == 1
    assert partial['reports'][0]['classification'] == 'audit_unavailable'
    print('PASS: ordered empty/capture STOP groups, probe separation, raw/full status and hex preservation, header-zero/nonzero-residual neutrality, bounded/missing sample handling, no pixel-validity inference.')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', nargs='?', type=Path)
    parser.add_argument('--output', type=Path)
    parser.add_argument('--self-test', action='store_true')
    args = parser.parse_args()
    if args.self_test:
        self_test()
        return
    if args.log is None or args.output is None:
        parser.error('provide a log file and --output, or --self-test')
    result = parse_text(args.log.read_text(errors='replace'), str(args.log))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(result, ensure_ascii=False, indent=2) + '\n')
    print(json.dumps({'output': str(args.output), 'reports': len(result['reports']),
                      'classifications': [r['classification'] for r in result['reports']],
                      'orphan_events': len(result['orphan_events'])}, ensure_ascii=False))


if __name__ == '__main__':
    main()
