## ADDED Requirements

### Requirement: The phone's hosts list is a persisted record
The companion app's hosts list SHALL be one file written by `PersistedRecordWriter` and read by `PersistedRecordReader`, with the shared header, CRC, backup and atomic replace. Its body SHALL be a schema record (tag 1, first) and one record per host (tag 2): id, name, address, port, user and pinned host key (its type and SHA-256 fingerprint), an optional jump host with its own address, port, user and pin, whether it is the notes hub, and the commands the user saved for that host (at most 32, each non-empty, at most 1024 bytes, with no control character, none saved twice).

#### Scenario: A list round-trips
- **WHEN** the app saves a hosts list and reads it back
- **THEN** every host, its jump host, both pins and its saved commands come back unchanged

#### Scenario: A damaged file
- **WHEN** the file's CRC does not match
- **THEN** the reader falls back to the backup or fails closed, as for every persisted file, and the app opens no link from a list it could not verify

### Requirement: The hosts record holds no key material
The hosts record SHALL hold only public host-key fingerprints. The phone's private keys SHALL live in separate files that only the bridge reads, each wrapped by an Android Keystore key.

#### Scenario: What the hosts file contains
- **WHEN** the hosts file is read byte by byte
- **THEN** it holds no private key, wrapped or not

### Requirement: The hosts decoder treats the file as untrusted
The decoder SHALL skip records with an unknown tag and bytes after the fields it knows inside a host record, and SHALL refuse the whole file when it is one the app could not have written. A `HostsRecordFuzz` target SHALL exercise it against committed seeds.

#### Scenario: A newer app's file in an older app
- **WHEN** the hosts file carries a record tag or trailing host fields the reader does not know
- **THEN** the hosts it knows load unchanged and the unknown parts are skipped

#### Scenario: A list the app could not have written
- **WHEN** the body has no schema record, a second schema record, a schema other than 1, a host before the schema, a cut inside a record, more than 256 hosts, two hosts with one id, a host that fails the app's own validation, or more than one notes hub
- **THEN** the whole file is refused with an error the app shows, and no host from it is used

#### Scenario: The decoder under fuzzing
- **WHEN** the `HostsRecordFuzz` target runs against its committed seeds
- **THEN** every body it accepts encodes and decodes back to the same list, and no input crashes it or trips a sanitizer
