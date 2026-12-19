## ADDED Requirements

### Requirement: The phone's hosts list is a persisted record
The companion app's hosts list SHALL be one file written by `PersistedRecordWriter` and read by `PersistedRecordReader`, with the shared header, CRC, backup and atomic replace. Its body SHALL be tagged records: a schema record (tag 1, the schema number, first) and one record per host (tag 2: the host's id, name, address, port, user and pinned host-key fingerprint, then an optional jump host with its own address, port, user and pin, then whether it is the notes hub). The record SHALL hold no private key material: the wrapped private keys are separate files that the bridge alone reads, and the hosts file holds only public host-key fingerprints. A reader SHALL skip a record with an unknown tag and bytes after the fields it knows inside a host record, so a newer app's file opens in an older one.

#### Scenario: A newer app's file in an older app
- **WHEN** the hosts file carries a record tag or trailing host fields the reader does not know
- **THEN** the hosts it knows load unchanged and the unknown parts are skipped

#### Scenario: A list the app could not have written
- **WHEN** the body has no schema record, a second schema record, a schema other than 1, a host before the schema, a cut inside a record, more than 256 hosts, two hosts with one id, a host that fails the app's own validation, or more than one notes hub
- **THEN** the whole file is refused with an error the app shows, and no host from it is used

#### Scenario: A damaged file
- **WHEN** the file's CRC does not match
- **THEN** the reader falls back to the backup or fails closed, as for every persisted file, and the app opens no link from a list it could not verify

#### Scenario: The decoder under fuzzing
- **WHEN** the `HostsRecordFuzz` target runs against its committed seeds
- **THEN** every body it accepts encodes and decodes back to the same list, and no input crashes it or trips a sanitizer
