# Streaming providers and service boundaries

## What nxdeck can route into its two decks

A deck source must expose audio PCM under a clear authorization model. The provider layer must never be called from the audio callback.

Supported/planned sources:

- Local files that the user owns or is licensed to play.
- Direct HTTP(S) audio streams for which the operator has playback and processing rights (for example, a permitted internet-radio stream).
- Personal media servers such as a self-hosted library, subject to the server owner's rights and the server's API terms.

Network playback will be implemented as a decoder worker feeding the same bounded PCM ring as local-file playback. The audio engine should not care whether PCM came from SD or a remote source.

## Spotify

Projects worth studying:

- Switify: https://github.com/DomazinUS/Switify
- NXpotify: https://github.com/etonedemid/NXpotify
- sys-tune: https://github.com/HookedBehemoth/sys-tune

NXpotify is a separate Spotify Connect receiver and requires Premium. Switify is a separate native client/overlay. They demonstrate that Spotify playback on Switch is possible, but they do not establish permission to feed Spotify recordings into a third-party DJ mixer.

Spotify's current Developer Policy is explicit: it says not to permit a device or system to segue, mix, remix, or overlap Spotify Content with any other audio content, including other Spotify Content. Its Developer Terms also prohibit stream ripping and unauthorized capture/copying. That directly rules out routing Spotify tracks into Deck A/B for beatmatching, EQ, pitch changes, crossfading or DJ transitions under the standard developer terms.

Decision: do not decode, capture, re-route or mix Spotify audio into Deck A/B. A future Spotify integration may be limited to metadata or remote playback controls, subject to the current Spotify Developer Terms and approval requirements. External Spotify Connect playback must remain outside the nxdeck mixer.

## YouTube Music

The YouTube Data API provides catalogue/metadata capabilities, not a supported raw audio feed for third-party DJ decks. YouTube's API policy guide explicitly says API clients must not offer audio-track separation or background playback of the YouTube player, and the policy also prohibits unauthorized downloading/caching or offline playback.

Decision: do not use stream extraction, signature deciphering, unofficial media URLs, DRM workarounds or background-playback circumvention to feed YouTube Music audio into the decks. A future catalog/search/deep-link integration can be evaluated against the current YouTube API terms, but audio must remain in an authorized YouTube player.

A Switch companion such as sys-tune-streaming can be investigated as a separate playback application, not as a source for nxdeck's mixer.

## Alternative: a real cloud library for DJ use

The practical route for cloud DJ crates is a personal media server (for example, Navidrome/OpenSubsonic or a user-controlled HTTP library). It can provide owned files, searchable metadata, playlists, artwork and authorized audio streams. This gives nxdeck a lawful, testable source without tying the mixer to proprietary consumer streaming DRM or unsupported extraction.

Before implementing any provider, record:
- provider and API version;
- applicable terms and allowed playback/processing;
- authentication and token storage requirements;
- whether audio is actually supplied to the app or playback stays in the provider's own player;
- rights/permission assumptions for mixing and public performance.
