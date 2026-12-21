"""Target environment and C++ language specification knowledge."""

from __future__ import annotations

from dataclasses import dataclass, field

STD_YEARS = {
    "c++98": 1998,
    "c++03": 1998,
    "c++11": 2011,
    "c++14": 2014,
    "c++17": 2017,
    "c++20": 2020,
    "c++2a": 2020,
    "c++23": 2023,
    "c++2b": 2023,
    "c++26": 2026,
    "c++2c": 2026,
    "c++29": 2029,
    "c++2d": 2029,
}


@dataclass
class TargetInfo:
    """Target ABI extracted from Path B IR `(layout ...)`."""

    short_width: int = 16
    int_width: int = 32
    long_width: int = 64
    long_long_width: int = 64
    pointer_width: int = 64
    size_width: int = 64
    endianness: str = "little"

    @classmethod
    def from_layout(cls, layout: dict[str, int]) -> "TargetInfo":
        ptr_w = layout.get("pointer", 8) * 8
        return cls(
            short_width=layout.get("short", 2) * 8,
            int_width=layout.get("int", 4) * 8,
            long_width=layout.get("long", 8) * 8,
            long_long_width=layout.get("long_long", 8) * 8,
            pointer_width=ptr_w,
            size_width=layout.get("long", 8) * 8,
        )

    def describe(self) -> list[str]:
        return [
            f"int width     : {self.int_width} bit",
            f"long width    : {self.long_width} bit",
            f"pointer width : {self.pointer_width} bit",
            f"endianness    : {self.endianness}",
        ]


@dataclass
class LanguageModel:
    """C++ standard rules for undefined behaviour."""

    std: str = "c++17"

    @property
    def year(self) -> int:
        return STD_YEARS.get(self.std.lower(), 2017)

    @property
    def signed_overflow_is_ub(self) -> bool:
        return True

    @property
    def unsigned_wraps(self) -> bool:
        return True

    @property
    def left_shift_of_negative_is_ub(self) -> bool:
        return self.year < 2020

    @property
    def left_shift_overflow_is_ub(self) -> bool:
        return self.year < 2020

    @property
    def twos_complement_guaranteed(self) -> bool:
        return self.year >= 2020

    @property
    def uninitialized_read_is_ub(self) -> bool:
        return self.year < 2026

    def describe(self) -> list[str]:
        return [
            f"C++ standard          : {self.std} ({self.year})",
            "signed overflow       : UB",
            "unsigned overflow     : wraps mod 2^N",
            "left shift negative   : " + ("UB" if self.left_shift_of_negative_is_ub else "defined (P0907R4)"),
            "left shift overflow   : " + ("UB" if self.left_shift_overflow_is_ub else "wraps mod 2^N"),
            "uninitialized read    : " + ("UB" if self.uninitialized_read_is_ub else "erroneous (P2795R5)"),
        ]


@dataclass
class Environment:
    target: TargetInfo
    language: LanguageModel

    def constants(self) -> dict[str, int]:
        char_bit = 8
        short_w = self.target.short_width
        int_w = self.target.int_width
        long_w = self.target.long_width
        llong_w = self.target.long_long_width
        size_w = self.target.size_width

        def smax(bits: int) -> int:
            return (1 << (bits - 1)) - 1

        def smin(bits: int) -> int:
            return -(1 << (bits - 1))

        def umax(bits: int) -> int:
            return (1 << bits) - 1

        table = {
            "CHAR_BIT": char_bit,
            "SCHAR_MIN": smin(char_bit),
            "SCHAR_MAX": smax(char_bit),
            "UCHAR_MAX": umax(char_bit),
            "SHRT_MIN": smin(short_w),
            "SHRT_MAX": smax(short_w),
            "USHRT_MAX": umax(short_w),
            "INT_MIN": smin(int_w),
            "INT_MAX": smax(int_w),
            "UINT_MAX": umax(int_w),
            "LONG_MIN": smin(long_w),
            "LONG_MAX": smax(long_w),
            "ULONG_MAX": umax(long_w),
            "LLONG_MIN": smin(llong_w),
            "LLONG_MAX": smax(llong_w),
            "ULLONG_MAX": umax(llong_w),
            "SIZE_MAX": umax(size_w),
            "PTRDIFF_MIN": smin(size_w),
            "PTRDIFF_MAX": smax(size_w),
        }
        camel = {
            "CHAR_BIT": "charBit",
            "SCHAR_MIN": "scharMin",
            "SCHAR_MAX": "scharMax",
            "UCHAR_MAX": "ucharMax",
            "SHRT_MIN": "shortMin",
            "SHRT_MAX": "shortMax",
            "USHRT_MAX": "ushortMax",
            "INT_MIN": "intMin",
            "INT_MAX": "intMax",
            "UINT_MAX": "uintMax",
            "LONG_MIN": "longMin",
            "LONG_MAX": "longMax",
            "ULONG_MAX": "ulongMax",
            "LLONG_MIN": "llongMin",
            "LLONG_MAX": "llongMax",
            "ULLONG_MAX": "ullongMax",
            "SIZE_MAX": "sizeMax",
            "PTRDIFF_MIN": "ptrdiffMin",
            "PTRDIFF_MAX": "ptrdiffMax",
        }
        for upper, lower in camel.items():
            table[lower] = table[upper]
        return table

    def describe(self) -> list[str]:
        return self.target.describe() + self.language.describe()
