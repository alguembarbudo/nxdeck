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
- NXMusic: https://github.com/emirluau/NXMusic

NXpotify is a separate Spotify Connect receiver and requires Premium. Switify is a separate native client/overlay. NXMusic is the most relevant discovery: its README says it streams YouTube Music in a Switch background sysmodule and can import Spotify playlists/liked songs by matching their metadata to YouTube Music results. This is not Spotify audio playback; the matched track is resolved from YouTube Music. NXMusic's README also states that it uses an approach ported from yt-dlp research and asks users to export YouTube Music browser cookies. Treat it as an architecture reference only, not as an authorized Deck source.

There is a separate official Spotify DJ integration with selected apps (Cross DJ, djay, eDJing, rekordbox, VirtualDJ and Serato) on supported mobile/desktop platforms. Spotify's support page requires Premium and lists iOS, Android, Mac and Windows; Nintendo Switch is not a supported device in that list. Spotify's announced Developer Policy for new developer applications expressly says a device/system must not segue, mix, remix or overlap Spotify Content with any other audio content, including Spotify Content. Existing developers are scheduled for the updated terms on January 7, 2027; new developers must comply from signup. Spotify staff also stated that the standard Developer Platform does not have an application process granting an exception to the DJ-mixing restriction.

Decision: do not decode, capture, re-route or mix Spotify audio into Deck A/B without a direct Spotify Partner authorization that explicitly covers this product and Switch. A standard Web API/Connect app is not such an authorization. An external Spotify Connect client remains separate from the nxdeck mixer.

## YouTube Music

The YouTube Data API provides catalogue/metadata capabilities, not a supported raw audio feed for third-party DJ decks. YouTube's API policy guide explicitly says API clients must not offer audio-track separation or background playback of the YouTube player, and the policy also prohibits unauthorized downloading/caching or offline playback.

NXMusic is an existing Switch homebrew player that claims YouTube Music streaming, but it uses an unofficial stream-resolution approach, browser-session cookies and a background sysmodule. Its audio path belongs to that separate service; its README does not describe a public PCM/IPC feed into another app's mixer. Its license is GPL-3.0-or-later, whereas nxdeck currently declares GPL-2.0-only, so copying its implementation would also raise a license-compatibility problem.

Decision: do not copy NXMusic's extractor, use exported Google session cookies, resolve hidden media URLs, or capture its background audio into Deck A/B. A catalog/search/deep-link integration can be evaluated against current YouTube API terms, but playback must remain in an authorized YouTube player. NXMusic can be run as a separate app, not as a source for the nxdeck mixer.

## Alternative: a real cloud library for DJ use

The practical route for cloud DJ crates is a personal media server (for example, Navidrome/OpenSubsonic or a user-controlled HTTP library). It can provide owned files, searchable metadata, playlists, artwork and authorized audio streams. This gives nxdeck a lawful, testable source without tying the mixer to proprietary consumer streaming DRM or unsupported extraction.

Before implementing any provider, record:
- provider and API version;
- applicable terms and allowed playback/processing;
- authentication and token storage requirements;
- whether audio is actually supplied to the app or playback stays in the provider's own player;
- rights/permission assumptions for mixing and public performance.
