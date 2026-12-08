# SPDX-License-Identifier: GPL-3.0-or-later
"""Builds the SDK symbol map for main.dol from DSY signatures, decomp layout and library alignment."""
import collections
import os

import align
import libalign
import ppcdol
import refmap

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, '..', '..'))
DSY_PATH = os.path.join(REPO, 'lib/ModernGekko/vendor/dolphin/Data/Sys/totaldb.dsy')

PROJECTS = [
    ('ss', 'ss/config/SOUE01'),
    ('ogws', 'ogws/config/RSPE01_01'),
    ('xenoblade', 'xenoblade/config/jp'),
    ('petari', 'Petari/config/RMGE01'),
    ('mkw', 'mkw/config/RMCP01'),
    ('wii-news-channel', 'wii-news-channel/config/HAGE'),
]


try:
    import dsy
except ImportError:
    dsy = None


def run(dol_path, decomp_root, analysis=None):
    """Runs the full naming pipeline; returns (dol, analysis, namer, stages) where stages counts each method."""
    dol = ppcdol.Dol(dol_path)
    analysis = analysis or ppcdol.Analysis(dol)
    namer = align.Namer()
    stages = {}

    import declutter
    if dsy is not None and os.path.isfile(DSY_PATH):
        db = dsy.load_dsy(DSY_PATH)
        hits = dsy.match(dol, analysis, db)
        for addr, (size, clean) in declutter.drop_dsy_collisions(hits, analysis).items():
            namer.add(addr, size, clean, 'dsy', 'totaldb.dsy')
    stages['dsy'] = len(namer.entries)

    projects = {}
    for label, rel in PROJECTS:
        path = os.path.join(decomp_root, rel)
        if os.path.isdir(path):
            projects[label] = refmap.load_project(path, label)
    trusted = set(namer.entries)
    for label, objs in projects.items():
        align.name_from_placements(analysis, objs, namer, label, trusted=trusted)
    stages['layout'] = len(namer.entries) - stages['dsy']

    known = {addr: e['name'] for addr, e in namer.entries.items()}
    libalign.build(analysis, projects, known, namer)
    stages['libalign'] = len(namer.entries) - stages['dsy'] - stages['layout']

    import slotfill
    before = len(namer.entries)
    slotfill.run(analysis, projects, namer)
    known = {addr: e['name'] for addr, e in namer.entries.items()}
    libalign.build(analysis, projects, known, namer)
    slotfill.run(analysis, projects, namer)
    stages['slotfill'] = len(namer.entries) - before

    name_lib = libalign.name_to_library(projects)
    removed = declutter.cluster_filter(namer, name_lib)
    removed += declutter.dedup_names(namer)
    stages['decluttered'] = len(removed)

    return dol, analysis, namer, stages, projects
