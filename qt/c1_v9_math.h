#pragma once
#include <array>

struct C1V9FilmSegment {
    float start, cubic, quadratic, linear, value;
};
std::array<C1V9FilmSegment, 7> c1V9FilmSegments();
float c1V9FilmEndSlope();
std::array<C1V9FilmSegment,8> c1V9P25FilmSegments();
float c1V9P25FilmEndSlope();
float c1V9P25Film(float x);
// Engine 900 ApplyExposure::applyFilmcurveV9: original LightPhase Auto / Film
// Standard controls, natural cubic with linear endpoint-tangent extrapolation.
// Applies independently to linear RGB channels; deliberately does not clamp.
float c1V9LightPhaseFilm(float x);
// Engine 900 applyGamma_REF, selected by POColorManager+204.
// true: original piecewise sqrt; false: pow(max(0,x),1/1.8).
// Both preserve outputs above 1. Call only for finite image samples.
float c1V9Gamma(float x, bool piecewise);
