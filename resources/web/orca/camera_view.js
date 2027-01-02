// Present the dashboard's own player. Moving or recreating its media element can
// disconnect WebRTC or restart an authenticated MJPEG stream.
document.addEventListener('DOMContentLoaded', () => {
    if (window !== window.top || window.opener || window.orcaCameraView) return;

    const labels = window.ORCA_UI_STRINGS;
    const controls = document.createElement('span');
    controls.className = 'orca-camera-controls';
    const style = document.createElement('style');
    style.textContent = `
        .orca-camera-controls {display:inline-flex;align-items:center;gap:4px;margin-inline:6px}
        .orca-camera-controls button {display:inline-grid;place-items:center;color:inherit;background:transparent;
            border:0;border-radius:4px;padding:4px;cursor:pointer;width:28px;height:28px}
        .orca-camera-controls button:hover, .orca-camera-controls button[aria-pressed="true"] {background:#8884}
        .orca-camera-controls button[hidden] {display:none}
        .orca-camera-controls svg {width:18px;height:18px;stroke:currentColor}
        [data-orca-camera-layout] {display:flex!important;flex-direction:column!important;align-items:stretch!important}
        [data-orca-camera-column] {display:contents!important}
        [data-orca-camera-first] {order:-1!important;width:100%!important;max-width:none!important}
        [data-orca-camera-stage="theatre"] {width:100%!important;aspect-ratio:16/9;height:auto!important;
            min-height:0!important;max-height:var(--orca-camera-height)!important}
        [data-orca-camera-stage="collapsed"] {position:absolute!important;width:320px!important;height:180px!important;
            min-height:0!important;clip-path:inset(100%)!important;pointer-events:none!important}
        [data-orca-camera-stage] :is(video,canvas,img.video-img,img#webcam_image),
        .webcam-container[data-orca-camera-stage] img {width:100%!important;height:100%!important;max-height:none!important;object-fit:contain}
        :is(video,img,canvas)[data-orca-camera-stage] {object-fit:contain}
        .video-container[data-orca-camera-stage] > .relative {width:100%;height:100%}
        [data-orca-camera-expand] .v-icon {transform:rotate(180deg)!important}
        [data-orca-camera-stage="theatre"] :is(.camera-image, iframe, img),
        .webcam-panel [data-orca-camera-stage="theatre"] div:has(video, canvas, img, iframe),
        #classicwebcam_container[data-orca-camera-stage="theatre"] #webcam_video_container div:has(video),
        #classicwebcam_container[data-orca-camera-stage="theatre"] :is(#webcam_rotator, #webcam_video_container,
            #webcam_img_container, .webcam_fixed_ratio, .webcam_fixed_ratio_inner, .rotation_target) {
            width:100%!important;height:100%!important;max-height:100%!important;padding:0!important;object-fit:contain}
        [data-orca-camera-stage="theatre"] :is(.camera-container, .row, .col) {
            height:100%;min-height:0;margin:0;padding:0}
    `;
    let stage, card, layout, scroller, popup, previewDocument, stopPreview, theatre = false;
    let moved, marker, playingVideo;
    let disclosure, reopenOnDock;
    const disclosureObserver = new MutationObserver(() => {
        if (disclosureExpanded()) {
            reopenOnDock = false;
            close();
        }
    });
    function disclosureExpanded() {
        // Mainsail applies "expanded" to the card when its body is collapsed.
        if (disclosure.matches('.btn-collapsible')) return !card.classList.contains('expanded');
        return disclosure.matches('.toggle-icon.rotated, [aria-expanded="true"]');
    }
    function expandDetached(event) {
        event.stopImmediatePropagation();
        close();
    }
    function collapseCameraCard() {
        // Fluidd unmounts the player on collapse. Keep it mounted and intercept
        // the header chevron only for the lifetime of the detached window.
        disclosure = card.querySelector('.collapsable-card-title > .row > :last-child button');
        if (disclosure) {
            disclosure.setAttribute('data-orca-camera-expand', '');
            disclosure.addEventListener('click', expandDetached, true);
            return;
        }
        disclosure = card.querySelector(':scope > .fdm-card-header .toggle-icon, .webcam-panel .btn-collapsible') ||
            Array.from(card.querySelectorAll('[aria-controls][aria-expanded]')).find(button =>
                document.getElementById(button.getAttribute('aria-controls'))?.contains(stage));
        if (!disclosure) return;
        reopenOnDock = disclosureExpanded();
        if (reopenOnDock) disclosure.click();
        const target = disclosure.matches('.btn-collapsible') ? card : disclosure;
        disclosureObserver.observe(target, {attributes:true, attributeFilter:['class', 'aria-expanded']});
    }
    const marked = [];
    function mark(node, name) {
        const attribute = 'data-orca-camera-' + name;
        node.setAttribute(attribute, '');
        marked.push([node, attribute]);
    }
    function button(click) {
        const element = document.createElement('button');
        element.type = 'button';
        element.addEventListener('click', event => { event.stopPropagation(); click(); });
        controls.appendChild(element);
        return element;
    }
    function icon(button, action) {
        button.innerHTML = labels['camera_' + action];
        button.title = labels[action];
        button.setAttribute('aria-label', labels[action]);
    }
    function fit() {
        if (!theatre || popup || !stage?.isConnected) return;
        const bounds = stage.getBoundingClientRect();
        const bottom = scroller === document.documentElement ? window.innerHeight :
            Math.min(window.innerHeight, scroller.getBoundingClientRect().bottom);
        const header = bounds.top - card.getBoundingClientRect().top;
        const height = Math.max(1, bottom - Math.max(bounds.top, header) - 48);
        stage.style.setProperty('--orca-camera-height', height + 'px');
    }
    const resize = new ResizeObserver(fit);
    function present(scrollToCamera = false) {
        for (const [node, attribute] of marked) node.removeAttribute(attribute);
        marked.length = 0;
        icon(pop, popup ? 'dock' : 'pop_out');
        icon(wide, theatre ? 'exit_theatre' : 'theatre');
        wide.hidden = !!popup;
        wide.setAttribute('aria-pressed', String(theatre));
        if (!stage) return;
        stage.removeAttribute('data-orca-camera-stage');
        stage.style.removeProperty('--orca-camera-height');
        if (popup) stage.dataset.orcaCameraStage = 'collapsed';
        else if (theatre) {
            mark(layout, 'layout');
            for (let node = card.parentElement; node && node !== layout; node = node.parentElement)
                mark(node, 'column');
            mark(card, 'first');
            stage.dataset.orcaCameraStage = 'theatre';
            if (scrollToCamera) card.scrollIntoView({block:'start'});
            fit();
        }
    }
    function dock() {
        if (!popup) return;
        stopPreview?.();
        stopPreview = null;
        restoreMedia();
        popup = null;
        previewDocument = null;
        disclosureObserver.disconnect();
        disclosure?.removeEventListener('click', expandDetached, true);
        disclosure?.removeAttribute('data-orca-camera-expand');
        if (reopenOnDock && disclosure.isConnected) disclosure.click();
        disclosure = null;
        reopenOnDock = false;
        present();
        document.dispatchEvent(new Event('orca-camera-layout'));
        // WebKit can pause a hidden autoplay video while the child keeps playing its stream.
        const video = playingVideo;
        playingVideo = null;
        if (video) queueMicrotask(() => {
            if (!popup && video.isConnected && video.paused && video.srcObject)
                video.play().catch(() => { video.controls = true; });
        });
    }
    function close() {
        const child = popup;
        dock();
        child?.close();
    }
    // Keep an MJPEG image visible to the browser decoder while the Device tab is
    // hidden. An embedded camera iframe likewise needs its own visible viewport.
    function restoreMedia() {
        if (marker?.isConnected) {
            if (moved.parentElement === previewDocument.body) marker.replaceWith(moved);
            else marker.remove();
        }
        moved = marker = null;
    }
    function activeSource() {
        if (stage.matches('video,canvas,img,iframe')) return stage;
        // OctoPrint keeps all three backends mounted and changes visibility
        // when switching streams. The image may already be in the child window.
        if (stage.id === 'classicwebcam_container') {
            const videos = stage.querySelector('#webcam_video_container');
            if (videos && getComputedStyle(videos).display !== 'none')
                return Array.from(videos.querySelectorAll('video')).find(video => getComputedStyle(video).display !== 'none');
            return stage.querySelector('#webcam_image') || moved;
        }
        return stage.querySelector('video,canvas,img.video-img,iframe') ||
            (moved && moved.parentElement === previewDocument.body && moved) || stage.querySelector('img');
    }
    function attach(child) {
        if (child !== popup || previewDocument === child.document) return;
        stopPreview?.();
        if (!previewDocument) {
            const source = activeSource();
            if (source?.srcObject && !source.paused) playingVideo = source;
            collapseCameraCard();
        }
        restoreMedia();
        const doc = previewDocument = child.document;
        const base = doc.createElement('base');
        base.href = document.baseURI;
        doc.head.appendChild(base);
        const canvas = doc.createElement('canvas');
        const ctx = canvas.getContext('2d');
        const video = doc.createElement('video');
        video.muted = video.playsInline = true;
        const status = doc.createElement('span');
        const toggle = doc.createElement('button');
        const css = doc.createElement('style');
        css.textContent = `
            body {margin:0;background:#111;color:#eee;font:14px system-ui;display:grid;place-items:center;height:100vh}
            video,canvas,iframe,body>img {position:absolute!important;inset:0!important;width:100%!important;height:100%!important;
                max-width:none!important;max-height:none!important;object-fit:contain;border:0}
            button {position:absolute;bottom:12px;left:12px;background:#222;color:white;
                border:1px solid #888;border-radius:4px;padding:4px 8px;cursor:pointer}
        `;
        doc.head.appendChild(css);
        doc.body.replaceChildren(canvas, video, status, toggle);
        let source, animation;
        function updateToggle() {
            const control = stage.querySelector('.video-control-btn');
            toggle.hidden = !control && !source?.controls;
            const player = video.srcObject ? video : source;
            const playing = control ? stage.classList.contains('is-playing') : player && !player.paused;
            toggle.textContent = playing ? labels.pause : labels.play;
        }
        toggle.onclick = () => {
            const control = stage.querySelector('.video-control-btn');
            if (control) {
                playingVideo = null;
                control.click();
                return;
            }
            const player = video.srcObject ? video : source;
            if (player.paused) {
                if (player === video) playingVideo = source;
                player.play().catch(() => { player.controls = true; });
            } else {
                playingVideo = null;
                player.pause();
                if (player === video) source.pause();
            }
            updateToggle();
        };
        function draw() {
            const width = source.videoWidth || (source.tagName === 'CANVAS' && source.width);
            const height = source.videoHeight || source.height;
            if (!width || !height || source.readyState < 2) return;
            if (canvas.width !== width || canvas.height !== height) {
                canvas.width = width;
                canvas.height = height;
            }
            ctx.drawImage(source, 0, 0);
            canvas.hidden = false;
        }
        function refresh() {
            child.clearInterval(animation);
            source = activeSource();
            const stream = source?.srcObject || null;
            video.hidden = !stream;
            if (video.srcObject !== stream) {
                video.srcObject = stream;
                if (stream && (!source.controls || !source.paused || source === playingVideo))
                    video.play().catch(() => { video.controls = true; });
            }
            canvas.hidden = true;
            if (moved && source !== moved) restoreMedia();
            if (source?.matches('img,iframe')) {
                if (!moved) {
                    marker = document.createComment('Camera feed');
                    moved = source;
                    source.before(marker);
                    doc.body.prepend(source);
                }
            } else if (!stream && source) {
                // Only canvas and URL-backed video need their frames copied.
                draw();
                animation = child.setInterval(draw, 40);
            }
            const text = !stream && canvas.hidden && !moved ? stage.textContent.trim() : '';
            if (status.textContent !== text) status.textContent = text;
            updateToggle();
        }
        present();
        const observer = new MutationObserver(refresh);
        observer.observe(stage, {childList:true, subtree:true, attributes:true,
            attributeFilter:['class', 'style', 'hidden', 'controls', 'src']});
        const events = ['loadedmetadata', 'emptied', 'play', 'pause'];
        for (const event of events) stage.addEventListener(event, refresh, true);
        video.onplay = video.onpause = updateToggle;
        stopPreview = () => {
            child.clearInterval(animation);
            observer.disconnect();
            for (const event of events) stage.removeEventListener(event, refresh, true);
            video.onplay = video.onpause = null;
        };
        refresh();
    }
    const pop = button(() => {
        if (popup) close();
        else {
            popup = window.open('about:blank#orca-camera', '_blank', 'popup,width=640,height=360');
            if (popup?.document.body) attach(popup);
        }
    });
    const wide = button(() => {
        theatre = !theatre;
        present(theatre);
        document.dispatchEvent(new Event("orca-camera-layout"));
    });
    function discover() {
        if (moved === stage && marker && !marker.isConnected) close();
        const mounted = stage?.isConnected && controls.isConnected;
        if (mounted && (popup || !stage.matches('video,canvas,img,iframe'))) return;
        // ElegooLink renders the container before a printer connects. Other
        // dashboards expose a conventional webcam widget, video or stream image.
        let next = document.querySelector('.fdm-card .video-container, #classicwebcam_container, #webcam_container, '
                + '.webcam-panel .v-card__text:has(video, canvas, img, iframe), .v-card .camera-container, .webcam-container');
        if (next?.matches('.camera-container')) next = next.closest('#card-content') || next;
        if (!next) {
            const feeds = document.querySelectorAll('video.webcam, video[id*="camera" i], video[id*="webcam" i], '
                + 'canvas.webcam, iframe[title*="webcam" i], img#webcam_image, img[src*="action=stream"], '
                + 'img[src$="/stream"], img[src*=".mjpg"], img[src*=".mjpeg"], '
                + 'body > video:only-child, body > .orca-camera-controls:first-child + video:last-child');
            next = Array.from(feeds).find(feed => feed.getClientRects().length && getComputedStyle(feed).visibility === 'visible');
        }
        if (stage === next && (mounted || !stage)) return;
        if (popup) close();
        stage = next;
        resize.disconnect();
        if (!stage) {
            controls.remove();
            present();
            return;
        }
        card = stage.closest('#webcam_plugins_container, .fdm-card, .v-card, .card, .panel, .accordion-group, section') || stage.parentElement;
        if (card === document.body || card === stage) card = stage;
        layout = card.parentElement.closest('.pc-layout, .mobile-layout, .v-row, .row, .row-fluid')
            || card.parentElement.closest('main, [role="main"], #content, #dashboard') || document.body;
        scroller = layout.parentElement;
        while (scroller !== document.documentElement && !/auto|scroll/.test(getComputedStyle(scroller).overflowY))
            scroller = scroller.parentElement;
        resize.observe(scroller);
        resize.observe(stage);
        const header = card.querySelector('.fdm-card-header-right, .collapsable-card-title, .card-header, .panel-heading, header .v-toolbar__content')
            || card.querySelector('.v-toolbar__content, header');
        if (header) header.prepend(controls);
        else stage.before(controls);
        if (!style.isConnected) document.head.appendChild(style);
        present();
    }
    window.orcaCameraView = {attach, dock, get active() { return theatre || !!popup; }};
    window.addEventListener('resize', fit);
    window.addEventListener('pagehide', close);
    new MutationObserver(discover).observe(document.body, {
        childList:true, subtree:true, attributes:true, attributeFilter:['src', 'hidden']
    });
    discover();
}, {once:true});
