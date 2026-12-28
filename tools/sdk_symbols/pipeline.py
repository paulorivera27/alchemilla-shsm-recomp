# SPDX-License-Identifier: GPL-3.0-or-later
"""Builds the SDK symbol map for main.dol from decompilation layouts and library alignment."""
import collections
import os

import align
import libalign
import ppcdol
import refmap

PROJECTS = [
    ('ss', 'ss/config/SOUE01'),
    ('ogws', 'ogws/config/RSPE01_01'),
    ('xenoblade', 'xenoblade/config/jp'),
    ('petari', 'Petari/config/RMGE01'),
    ('mkw', 'mkw/config/RMCP01'),
    ('wii-news-channel', 'wii-news-channel/config/HAGE'),
]


def run(dol_path, decomp_root, analysis=None):
    """Runs the full naming pipeline; returns (dol, analysis, namer, stages) where stages counts each method."""
    dol = ppcdol.Dol(dol_path)
    analysis = analysis or ppcdol.Analysis(dol)
    namer = align.Namer()
    stages = {}

    import declutter

    projects = {}
    for label, rel in PROJECTS:
        path = os.path.join(decomp_root, rel)
        if os.path.isdir(path):
            projects[label] = refmap.load_project(path, label)
    for label, objs in projects.items():
        align.name_from_placements(analysis, objs, namer, label)
    stages['layout'] = len(namer.entries)

    known = {addr: e['name'] for addr, e in namer.entries.items()}
    libalign.build(analysis, projects, known, namer)
    stages['libalign'] = len(namer.entries) - stages['layout']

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
