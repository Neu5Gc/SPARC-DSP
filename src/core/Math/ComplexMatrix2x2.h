#pragma once

#include <array>
#include <complex>
#include <limits>

namespace xtc
{
struct ComplexMatrix2x2
{
    using Complex = std::complex<double>;

    Complex m00 {};
    Complex m01 {};
    Complex m10 {};
    Complex m11 {};

    static ComplexMatrix2x2 identity()
    {
        return { { 1.0, 0.0 }, {}, {}, { 1.0, 0.0 } };
    }

    Complex determinant() const
    {
        return (m00 * m11) - (m01 * m10);
    }

    Complex trace() const
    {
        return m00 + m11;
    }

    ComplexMatrix2x2 hermitian() const
    {
        return { std::conj (m00), std::conj (m10), std::conj (m01), std::conj (m11) };
    }

    ComplexMatrix2x2 inverse (double epsilon = 1.0e-12) const
    {
        const auto det = determinant();
        const auto detMagnitude = std::abs (det);

        if (detMagnitude < epsilon)
            return {};

        const auto invDet = Complex { 1.0, 0.0 } / det;
        return {  m11 * invDet,
                 -m01 * invDet,
                 -m10 * invDet,
                  m00 * invDet };
    }

    double frobeniusNorm() const
    {
        return std::sqrt (std::norm (m00) + std::norm (m01) + std::norm (m10) + std::norm (m11));
    }

    double conditionNumber (double epsilon = 1.0e-12) const
    {
        const auto gram = ComplexMatrix2x2 {
            std::conj (m00) * m00 + std::conj (m10) * m10,
            std::conj (m00) * m01 + std::conj (m10) * m11,
            std::conj (m01) * m00 + std::conj (m11) * m10,
            std::conj (m01) * m01 + std::conj (m11) * m11
        };
        const auto traceValue = std::real (gram.m00 + gram.m11);
        const auto detValue = std::real (gram.determinant());
        const auto halfTrace = 0.5 * traceValue;
        const auto discriminant = std::max (0.0, (halfTrace * halfTrace) - detValue);
        const auto root = std::sqrt (discriminant);
        const auto maxEigen = std::max (epsilon, halfTrace + root);
        const auto minEigen = std::max (epsilon, halfTrace - root);
        return std::sqrt (maxEigen / minEigen);
    }
};

inline ComplexMatrix2x2 operator+ (const ComplexMatrix2x2& lhs, const ComplexMatrix2x2& rhs)
{
    return { lhs.m00 + rhs.m00, lhs.m01 + rhs.m01, lhs.m10 + rhs.m10, lhs.m11 + rhs.m11 };
}

inline ComplexMatrix2x2 operator- (const ComplexMatrix2x2& lhs, const ComplexMatrix2x2& rhs)
{
    return { lhs.m00 - rhs.m00, lhs.m01 - rhs.m01, lhs.m10 - rhs.m10, lhs.m11 - rhs.m11 };
}

inline ComplexMatrix2x2 operator* (const ComplexMatrix2x2& lhs, const ComplexMatrix2x2& rhs)
{
    return {
        (lhs.m00 * rhs.m00) + (lhs.m01 * rhs.m10),
        (lhs.m00 * rhs.m01) + (lhs.m01 * rhs.m11),
        (lhs.m10 * rhs.m00) + (lhs.m11 * rhs.m10),
        (lhs.m10 * rhs.m01) + (lhs.m11 * rhs.m11)
    };
}

inline ComplexMatrix2x2 operator* (const ComplexMatrix2x2& lhs, double scalar)
{
    return {
        lhs.m00 * scalar,
        lhs.m01 * scalar,
        lhs.m10 * scalar,
        lhs.m11 * scalar
    };
}

inline ComplexMatrix2x2 operator* (double scalar, const ComplexMatrix2x2& rhs)
{
    return rhs * scalar;
}
} // namespace xtc
