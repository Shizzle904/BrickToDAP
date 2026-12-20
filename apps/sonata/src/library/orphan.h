#ifndef SONATA_ORPHAN_H
#define SONATA_ORPHAN_H

/*
 * Tag saves up to v0.1.2 swapped files through hidden ".vibe_bak.<ext>" / ".vibe_edit.<ext>"
 * names; losing power in between left the song invisible. In <dir>, give every backup a
 * visible name ("recovered_N.<ext>", reported through found) and delete the half-written
 * copies. Returns the number of songs recovered.
 */
int lib_recover_dir(const char *dir, void (*found)(const char *path, void *user), void *user);

#endif /* SONATA_ORPHAN_H */
