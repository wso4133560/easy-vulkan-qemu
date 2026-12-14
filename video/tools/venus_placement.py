"""Opt-in Linux placement experiment for one private, initially unrestricted Venus VM.

The caller owns VM selection and lifetime. Never change host policies or touch other
VMs. Only apply a new placement between runs, after checking the original CPU mask.
"""
import os
from pathlib import Path
import re


def cpus(text):
    out = set()
    for part in text.strip().split(','):
        bounds = part.split('-')
        if len(bounds) not in (1, 2) or not all(x.isdecimal() for x in bounds):
            raise ValueError('invalid CPU range')
        a, b = int(bounds[0]), int(bounds[-1])
        if a > b or b > 65535:
            raise ValueError('invalid CPU index')
        out.update(range(a, b+1))
    return out


def layout(allowed, local, topology, count):
    """Use one sibling per physical core. Leave at least two cores for services."""
    physical = {}
    for i in sorted(allowed & local):
        physical.setdefault(topology[i], i)
    pool = list(physical.values())
    if count < 1 or count+2 > len(pool):
        raise ValueError('insufficient local physical cores')
    start = (len(pool)-count)//2
    vcpus = pool[start:start+count]
    return vcpus, set(pool) - set(vcpus)


def gpu_layout(pci, count):
    if not re.fullmatch(r'[a-fA-F0-9]{4}:[a-fA-F0-9]{2}:[a-fA-F0-9]{2}\.[0-7]', pci):
        raise ValueError('expected PCI domain:bus:device.function')
    gpu = Path('/sys/bus/pci/devices') / pci
    if int((gpu/'class').read_text(), 16) >> 16 != 3:
        raise ValueError('expected display controller')
    if int((gpu/'numa_node').read_text()) < 0:
        raise ValueError('no NUMA association')
    local = cpus((gpu/'local_cpulist').read_text())
    allowed = os.sched_getaffinity(0)
    topology = {}
    for i in local & allowed:
        root = Path('/sys/devices/system/cpu') / f'cpu{i}' / 'topology'
        topology[i] = tuple(int((root/f).read_text()) for f in ('physical_package_id', 'core_id'))
    return layout(allowed, local, topology, count)


def plan(tasks, vcpus, service):
    if not service or len(set(vcpus)) != len(vcpus) or set(vcpus) & set(service):
        raise ValueError('overlapping CPUs or empty service pool')
    used = set()
    targets = {}
    for tid, name, main in tasks:
        m = re.fullmatch(r'CPU (\d+)/KVM', name) if main else None
        if m:
            index = int(m[1])
            if index in used or index >= len(vcpus):
                raise ValueError('duplicate or unexpected vCPU')
            used.add(index)
            targets[tid] = {vcpus[index]}
        else:
            targets[tid] = set(service)
    if len(used) != len(vcpus):
        raise ValueError('incomplete KVM thread list')
    return targets


def apply(targets, allowed):
    """Apply to a validated thread set, reverting surviving threads after errors."""
    before = {tid: os.sched_getaffinity(tid) for tid in targets}
    if any(not mask or not mask <= allowed for mask in targets.values()):
        raise ValueError('target outside allowed CPU set')
    changed = []
    try:
        for tid, mask in targets.items():
            if before[tid] == mask:
                continue
            os.sched_setaffinity(tid, mask)
            changed.append(tid)
            if os.sched_getaffinity(tid) != mask:
                raise RuntimeError('placement was not applied')
    except Exception:
        for tid in reversed(changed):
            try:
                os.sched_setaffinity(tid, before[tid])
            except ProcessLookupError:
                pass
        raise
    return before
