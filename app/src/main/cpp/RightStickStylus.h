#pragma once

#include <algorithm>
#include <cmath>

class RightStickStylus {
public:
    void setArea(int x, int y, int width, int height, float speed = 1.0f, bool shortSwipes = false) {
        centerX = std::clamp(x, 4, 251);
        centerY = std::clamp(y, 4, 187);
        halfWidth = std::clamp(width, 4, std::min(centerX, 255 - centerX));
        halfHeight = std::clamp(height, 4, std::min(centerY, 191 - centerY));
        speedMultiplier = std::clamp(speed, 0.25f, 4.0f);
        centeredSwipes = shortSwipes;
    }

    template<typename Touch, typename Release>
    void step(float stickX, float stickY, Touch touch, Release release) {
        velocityX += (stickX * 3.5f * speedMultiplier - velocityX) * 0.42f;
        velocityY += (stickY * 3.0f * speedMultiplier - velocityY) * 0.42f;
        if (!down) {
            // Start on the side opposite the drag direction for a longer stroke.
            // Keep the other axis centered for a purely horizontal or vertical turn.
            const float travel = std::max(std::abs(stickX), std::abs(stickY));
            const float anchorScale = !centeredSwipes && travel > 0 ? 0.85f / travel : 0.0f;
            x = centerX - stickX * anchorScale * halfWidth;
            y = centerY - stickY * anchorScale * halfHeight;
            down = true;
            swipeFrames = 0;
            touch(std::lround(x), std::lround(y));
            return;
        }

        float nextX = x + velocityX;
        float nextY = y + velocityY;
        if (centeredSwipes) {
            nextX = std::clamp(nextX, float(centerX - halfWidth), float(centerX + halfWidth));
            nextY = std::clamp(nextY, float(centerY - halfHeight), float(centerY + halfHeight));
        }
        // Stay in the middle of the touchscreen, clear of perimeter controls.
        // Give the game a full frame with the stylus up before starting a new drag.
        if (std::abs(nextX - centerX) > halfWidth || std::abs(nextY - centerY) > halfHeight ||
            (centeredSwipes && (swipeFrames >= 6 || (nextX == x && nextY == y)))) {
            down = false;
            release();
            return;
        }
        x = nextX;
        y = nextY;
        if (centeredSwipes) ++swipeFrames;
        touch(std::lround(x), std::lround(y));
    }

    template<typename Release>
    void stop(Release release) {
        velocityX = 0;
        velocityY = 0;
        if (down) {
            down = false;
            release();
        }
    }

private:
    int centerX = 128;
    int centerY = 96;
    int halfWidth = 81;
    int halfHeight = 40;
    float x = centerX;
    float y = centerY;
    float velocityX = 0;
    float velocityY = 0;
    float speedMultiplier = 1.0f;
    int swipeFrames = 0;
    bool centeredSwipes = false;
    bool down = false;
};
