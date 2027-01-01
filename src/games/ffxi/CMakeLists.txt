# Keep the local build path out of the released addon.
target_link_options(${ADDON} PRIVATE "$<$<CONFIG:Release>:/PDBALTPATH:renodx-ffxi.pdb>")
