#pragma once

#include "point.h"

namespace jpip {
    /**
     * Contains the information of a packet.
     */
    class Packet {
    public:
        int layer;            ///< Quality layer.
        int component;        ///< Component number.
        int resolution;        ///< Resolution level.
        Point precinct_xy;    ///< Precinct coordinate.

        /**
         * Initializes the object to zero.
         */
        Packet() {
            layer = resolution = component = 0;
        }

        /**
         * Initializes the object.
         */
        Packet(int layer, int resolution, int component, Point precinct_xy) {
            this->layer = layer;
            this->resolution = resolution;
            this->component = component;
            this->precinct_xy = precinct_xy;
        }
    };
}
