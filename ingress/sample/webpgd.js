(function() {
    // Leds stuff
    var MAX_LEDS = 24;
    var ALARM_LED = 12 - 1; //0-based
    var PRG_LED = 7 - 1; //0-based
    var BACKLIGHT_LED = 24 - 1; //0-based

    var WEBPGD_IMGS_PATH = "imgs";
    var ALARM_LED_NAME = "alarm";
    var PRG_LED_NAME = "prg";
    var UP_LED_NAME = "up";
    var ENTER_LED_NAME = "enter";
    var DOWN_LED_NAME = "down";
    var ESC_LED_NAME = "esc";

    // Display stuff
    var PIXELS_PER_DISPLAY_PIXEL_WIDTH = 4;
    var PIXELS_PER_DISPLAY_PIXEL_HEIGHT = 4;
    var PIXEL_COLOR_ON = '#000000';
    var PIXEL_COLOR_OFF = '#6ABCE7';

    var mDisplay = new Display();
    var mProtocol = new Protocol(mDisplay, {
            refreshDisplay: refreshDisplay,
            refreshLedStatus: refreshLedStatus,
            performBeep: performBeep
        });
    var mLedStatus = 0;
    var mImgPixelOn;
    var mImgPixelOff;

    var MK_MODE_NONE = 0;
    var MK_MODE_SHORT = 1;
    var MK_MODE_LONG = 2;
    var mMultiKeyMode = MK_MODE_NONE;
    var mHardwareKeys = [Keys.KEY_ALARM, Keys.KEY_PRG, Keys.KEY_ESC, Keys.KEY_UP, Keys.KEY_ENTER, Keys.KEY_DOWN];
    var mMultiKeySelect;
    var mButtonsDefs = [
        { name: ALARM_LED_NAME, key: Keys.KEY_ALARM },
        { name: PRG_LED_NAME, key: Keys.KEY_PRG },
        { name: UP_LED_NAME, key: Keys.KEY_UP },
        { name: ENTER_LED_NAME, key: Keys.KEY_ENTER },
        { name: DOWN_LED_NAME, key: Keys.KEY_DOWN },
        { name: ESC_LED_NAME, key: Keys.KEY_ESC }
    ];
    var isReadOnly = false;

    function clearMultikeyChoice() {
        for (var i = 0; i < mHardwareKeys.length; i++) {
            mMultiKeySelect[i] = false;
        }

        mMultiKeyMode = MK_MODE_NONE;
        $('#multiBtn').removeClass( "multiKeyShortPressed" );
        $('#multiBtn').removeClass( "multiKeyLongPressed" );
        $('.kbrButton', '#pgdTable').removeClass('kbrButtonPressed');
    }

    function checkMultipleKeySelection() {
        var key1Val = null;
        var key2Val = null;

        for (var i = 0; i < mHardwareKeys.length; i++) {
            if (mMultiKeySelect[i]) {
                if (key1Val == null) {
                    key1Val = mHardwareKeys[i].value;
                } else {
                    key2Val = mHardwareKeys[i].value;
                    // found 2, send'em now!
                    break;
                }
            }
        }

        if (key1Val != null && key2Val != null) {
            switch (mMultiKeyMode) {
                case MK_MODE_SHORT:
                    mProtocol.keyPressed([key1Val, key2Val]);
                    break;
                case MK_MODE_LONG:
                    mProtocol.keyLongPressed([key1Val, key2Val]);
                    break;
            }

            mProtocol.keyReleased();
            clearMultikeyChoice();
        }
    }

    function onShortBtnClick() {
        /* if in readonly mode do not process events... */
        if (isReadOnly) {
            return;
        }

        switch (mMultiKeyMode) {
            case MK_MODE_SHORT:
                // exit multikey procedure
                clearMultikeyChoice();
                break;

            case MK_MODE_LONG:
                $('#multiBtn').toggleClass( "multiKeyLongPressed" );
            case MK_MODE_NONE:
                $('#multiBtn').toggleClass( "multiKeyShortPressed" );
                mMultiKeyMode = MK_MODE_SHORT;
                break;
        }
    }

    function onLongBtnClick() {
        /* if in readonly mode do not process events... */
        if (isReadOnly) {
            return;
        }

        switch (mMultiKeyMode) {
            case MK_MODE_LONG:
                // exit multikey procedure
                clearMultikeyChoice();
                break;

            case MK_MODE_SHORT:
                $('#multiBtn').toggleClass( "multiKeyShortPressed" );
            case MK_MODE_NONE:
                $('#multiBtn').toggleClass( "multiKeyLongPressed" );
                mMultiKeyMode = MK_MODE_LONG;
                break;
        }
    }

    function onPress(obj, key) {
        /* if in readonly mode do not process events... */
        if (isReadOnly) {
            return;
        }

        if (mMultiKeyMode != MK_MODE_NONE) {
            // search current item, if selected deselect it, if not selected select it
            for (var i = 0; i < mHardwareKeys.length; i++) {
                if (mHardwareKeys[i].value == key.value) {
                    if (mMultiKeySelect[i]) {
                        // was selected, deselect it
                        mMultiKeySelect[i] = false;
                        obj.removeClass('kbrButtonPressed');
                    } else {
                        // was not selected, select it and check if a couple is selected
                        mMultiKeySelect[i] = true;
                        obj.addClass('kbrButtonPressed');
                    }
                    break;
                }
            }
        } else {
            obj.addClass('kbrButtonPressed');
            mProtocol.keyPressed([key.value]);
        }
    }

    function onRelease(obj) {
        if (mMultiKeyMode != MK_MODE_NONE) {
            checkMultipleKeySelection();
        } else {
            obj.removeClass('kbrButtonPressed');
            mProtocol.keyReleased();
        }
    }

    function buildLedImageFilePath(name, status) {
        return WEBPGD_IMGS_PATH + "/" + name + "_" + (status ? "on" : "off") + ".svg";
    }

    /*
       This function is called to refresh display leds.
       Display leds are identified by their name (see refreshLedStatus).
       Led status is mapped in a corresponding image:
       - name_off.svg: image used when the led is OFF
       - name_on.svg: image used when the led is ON
       This function assumes led image is used as background of a button identified
       by the led name (id="name_btn").
       For example the alarm led is named "alarm", in the page body there is a button
       defined this way:
       <input type"button "id="alarm_btn"...
       and on the web server there are 2 images:
       - alarm_on.svg
       - alarm_off.svg
     */
    function setDisplayLed(name, status) {
        $('#' + name + '_led').css({
            "background-image": "url('" + buildLedImageFilePath(name, status) + "')"
        });
    }

    /*
        This function is called by the Protocol whenever leds status changes.
     */
    function refreshLedStatus(ledStatusMask) {
        if( typeof (window.refreshLedStatus) == 'function' ) {
            if (window.refreshLedStatus(ledStatusMask)) {
                // event consumed
                return;
            }
        }

        var changedLed = (mLedStatus ^ ledStatusMask);

        if ( changedLed !== 0 ) {
            for( var i = 0; i < MAX_LEDS; i++ ) {
                var ledMask = (1 << i);

                if ( changedLed & ledMask ) {
                    switch ( i ) {
                        case ALARM_LED:
                            setDisplayLed(ALARM_LED_NAME, !!(ledStatusMask & ledMask));
                        break;
                        case PRG_LED:
                            setDisplayLed(PRG_LED_NAME, !!(ledStatusMask & ledMask));
                        break;
                        case BACKLIGHT_LED:
                            /* backlight led has a NEGATED logic */
                            setDisplayLed(UP_LED_NAME, !(ledStatusMask & ledMask));
                            setDisplayLed(ENTER_LED_NAME, !(ledStatusMask & ledMask));
                            setDisplayLed(DOWN_LED_NAME, !(ledStatusMask & ledMask));
                            setDisplayLed(ESC_LED_NAME, !(ledStatusMask & ledMask));
                        break;
                    }
                }
            }
            mLedStatus = ledStatusMask;
        }
    }

    function performBeep(on, reason) {
        if( typeof (window.performBeep) == 'function' ) {
            if (window.performBeep(on, reason)) {
                // event consumed
                return;
            }
        }
        // handle beep...
    }

    function refreshDisplay(delta) {
        if( typeof (window.refreshDisplay) == 'function' ) {
            if (window.refreshDisplay(delta)) {
                // event consumed
                return;
            }
        }

        var displayBuffer = mDisplay.getDisplayBuffer();

        var refreshArea = delta || new DirtyRegion(0, 0, displayBuffer.length - 1,
                                                   mDisplay.getDisplayWidthPixels() - 1);

        var startRow = refreshArea.getMinRowIdx();
        var endRow = refreshArea.getMaxRowIdx() + 1;
        var startColIdx = refreshArea.getMinColOffset();
        var endColIdx = refreshArea.getMaxColOffset() + 1;

        var start = new Date().getTime();
        var cv = document.getElementById('lcdCanvas');
        var ctx = cv.getContext('2d');

        ctx.fillStyle = PIXEL_COLOR_OFF;
        ctx.fillRect(startColIdx * PIXELS_PER_DISPLAY_PIXEL_WIDTH,
                    (startRow * mDisplay.getPixelsPerPhysicalRow()) * PIXELS_PER_DISPLAY_PIXEL_HEIGHT,
                    (endColIdx - startColIdx) * PIXELS_PER_DISPLAY_PIXEL_WIDTH,
                    (endRow - startRow) * mDisplay.getPixelsPerPhysicalRow() * PIXELS_PER_DISPLAY_PIXEL_HEIGHT);

        for( var i = startRow; i < endRow; i++ ) {
            var row = displayBuffer[i];

            for( var j = startColIdx; j < endColIdx; j++ ) {
                var colData = row[j];

                for( var k = 0; k < mDisplay.getPixelsPerPhysicalRow(); k++ ) {
                    var mask = (1 << k);
                    var imgToDraw;

                    if ((colData & mask) !== 0) {
                        imgToDraw = mImgPixelOn;
                    } else {
                        imgToDraw = mImgPixelOff;
                    }

                    ctx.drawImage(imgToDraw, j * PIXELS_PER_DISPLAY_PIXEL_WIDTH, (i * mDisplay.getPixelsPerPhysicalRow() + k ) * PIXELS_PER_DISPLAY_PIXEL_HEIGHT);
                }
            }
        }
    }

    function initLedImages() {
        // preload button led images in OFF state
        setDisplayLed(ALARM_LED_NAME, true);
        setDisplayLed(PRG_LED_NAME, true);
        setDisplayLed(UP_LED_NAME, true);
        setDisplayLed(ENTER_LED_NAME, true);
        setDisplayLed(DOWN_LED_NAME, true);
        setDisplayLed(ESC_LED_NAME, true);

        setDisplayLed(ALARM_LED_NAME, false);
        setDisplayLed(PRG_LED_NAME, false);
        setDisplayLed(UP_LED_NAME, false);
        setDisplayLed(ENTER_LED_NAME, false);
        setDisplayLed(DOWN_LED_NAME, false);
        setDisplayLed(ESC_LED_NAME, false);
    }

    function initMultiKeys() {
        mMultiKeySelect = new Array(mHardwareKeys.length);
    }

    function createDisplayPixelImage(color) {
        var cv = document.createElement('canvas');

        cv.width = PIXELS_PER_DISPLAY_PIXEL_WIDTH;
        cv.height = PIXELS_PER_DISPLAY_PIXEL_HEIGHT;

        var ctx = cv.getContext('2d');

        ctx.fillStyle = color;
        ctx.fillRect(0, 0, PIXELS_PER_DISPLAY_PIXEL_WIDTH, PIXELS_PER_DISPLAY_PIXEL_HEIGHT);

        return cv;
    }

    function fillDisplayWithTmpPattern() {
        var cv = document.getElementById('lcdCanvas');
        var ctx = cv.getContext('2d');

        for (var i = 0; i < mDisplay.getDisplayHeightPixels(); i++) {
            var comparison = i % 2;

            for (var j = 0; j < mDisplay.getDisplayWidthPixels(); j++) {
                var imgToDraw;

                if (j % 2 === comparison) {
                    imgToDraw = mImgPixelOn;
                } else {
                    imgToDraw = mImgPixelOff;
                }

                ctx.drawImage(imgToDraw, j * PIXELS_PER_DISPLAY_PIXEL_WIDTH, i * PIXELS_PER_DISPLAY_PIXEL_HEIGHT);
            }
        }
    }

    function findBestRatio() {
        var width = $('#lcdCanvascontainer').outerWidth();
        var ratio = width / mDisplay.getDisplayWidthPixels();

        PIXELS_PER_DISPLAY_PIXEL_WIDTH = Math.floor(ratio);
        PIXELS_PER_DISPLAY_PIXEL_HEIGHT = Math.floor(ratio);
    }

    function initCanvas() {
        var cv = document.getElementById('lcdCanvas');
        var ctx = cv.getContext('2d');

        findBestRatio();

        /* canvas width and height are NOT related to style, they are like an image width/height property */
        ctx.canvas.width = PIXELS_PER_DISPLAY_PIXEL_WIDTH * mDisplay.getDisplayWidthPixels();
        ctx.canvas.height = PIXELS_PER_DISPLAY_PIXEL_HEIGHT * mDisplay.getDisplayHeightPixels();

        $('#lcdCanvas').width(ctx.canvas.width + 'px').height(ctx.canvas.height + 'px');

        mImgPixelOn = createDisplayPixelImage(PIXEL_COLOR_ON);
        mImgPixelOff = createDisplayPixelImage(PIXEL_COLOR_OFF);
    }

    function loadButtonImageCache() {
        var imageArray = [WEBPGD_IMGS_PATH + '/ShortPress_DOWN.svg',
                          WEBPGD_IMGS_PATH + '/LongPress_DOWN.svg',
                          WEBPGD_IMGS_PATH + '/Button_DOWN.svg'];

        for (var i = 0; i < mButtonsDefs.length; i++) {
            imageArray.push(buildLedImageFilePath(mButtonsDefs[i].name, true));
            imageArray.push(buildLedImageFilePath(mButtonsDefs[i].name, false));
        }

        var hidden = $('body').append('<div id="img-cache" style="display:none"/>').children('#img-cache');

        $.each(imageArray, function (i, val) {
          $('<img/>').attr('src', val).appendTo(hidden);
        });
    }

    function bindKbrButton(opts) {
        $('#' + opts.name + '_button').mousedown(function() {
            onPress($(this), opts.key);
        }).mouseup(function() {
            onRelease($(this));
        }).mouseout(function() {
            onRelease($(this));
        });
    }

    function bindEvents() {
        for (var i = 0; i < mButtonsDefs.length; i++) {
            bindKbrButton(mButtonsDefs[i]);
        }

        $('#multikey_short_button').click(function() {
            onShortBtnClick();
        });

        $('#multikey_long_button').click(function() {
            onLongBtnClick();
        });
    }

    (function() {
        var query = window.location.search.substring(1);
        var params = query.split('&');
        for (var i = 0; i < params.length; i++) {
            var pos = params[i].indexOf('=');
            if (pos > 0) {
                var key = params[i].substring(0,pos);
                if (key == "readonly") {
                    isReadOnly = parseInt(params[i].substring(pos+1));
                }
            }
        }
    })();

    $(window).load(function() {
        initCanvas();

        initLedImages();

        initMultiKeys();

        loadButtonImageCache();

        bindEvents();

        fillDisplayWithTmpPattern();

        mProtocol.startProtocol();
    });
})();

// forward custom events to parent since we are an iframe
function inIframe() {
    try {
        return window.self !== window.top;
    } catch (e) {
        return true;
    }
}

function refreshLedStatus(ledStatusMask) {
    if (inIframe() &&
        typeof (parent.refreshLedStatus) == 'function') {
            return parent.refreshLedStatus(ledStatusMask);
    }

    return false;
}
function performBeep(on, reason) {
    if (inIframe() &&
        typeof (parent.performBeep) == 'function') {
            return parent.performBeep(on, reason);
    }

    return false;
}
function refreshDisplay(delta) {
    if (inIframe() &&
        typeof (parent.refreshDisplay) == 'function') {
            return parent.refreshDisplay(delta);
    }

    return false;
}