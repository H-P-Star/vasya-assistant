use std::collections::VecDeque;

const FRAME_SAMPLES: usize = 1600;
const HISTORY_SIZE: usize = 100;

pub(crate) struct SpeechActivity {
    history: VecDeque<f64>,
    frame_power: f64,
    frame_samples: usize,
    frames: usize,
    floor: f64,
    minimum: f64,
}

impl SpeechActivity {
    pub(crate) fn new(configured_threshold: f32) -> Self {
        Self {
            history: VecDeque::with_capacity(HISTORY_SIZE),
            frame_power: 0.0,
            frame_samples: 0,
            frames: 0,
            floor: 0.0,
            minimum: f64::from(configured_threshold) * 32768.0,
        }
    }

    pub(crate) fn quiet(&mut self, samples: &[i16]) -> bool {
        if samples.is_empty() {
            return true;
        }
        let mut whole_power = 0.0;
        let mut remaining = samples;
        while !remaining.is_empty() {
            let count = (FRAME_SAMPLES - self.frame_samples).min(remaining.len());
            let (frame, tail) = remaining.split_at(count);
            let power: f64 = frame.iter().map(|&sample| f64::from(sample).powi(2)).sum();
            whole_power += power;
            self.frame_power += power;
            self.frame_samples += count;
            remaining = tail;
            if self.frame_samples == FRAME_SAMPLES {
                self.record_frame();
            }
        }
        let threshold = (self.floor * 2.6).clamp(110.0, 900.0).max(self.minimum);
        whole_power <= threshold * threshold * samples.len() as f64
    }

    fn record_frame(&mut self) {
        if self.history.len() == HISTORY_SIZE {
            self.history.pop_front();
        }
        self.history
            .push_back((self.frame_power / FRAME_SAMPLES as f64).sqrt());
        self.frame_power = 0.0;
        self.frame_samples = 0;
        self.frames += 1;
        if self.history.len() >= 10 && self.frames % 5 == 0 {
            let mut history = [0.0; HISTORY_SIZE];
            let history = &mut history[..self.history.len()];
            for (output, input) in history.iter_mut().zip(&self.history) {
                *output = *input;
            }
            self.floor = *history
                .select_nth_unstable_by(history.len() / 10, f64::total_cmp)
                .1;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn adapts_to_background_with_irregular_capture_buffers() {
        let mut gate = SpeechActivity::new(0.001);
        assert!(!gate.quiet(&[200; 37]));
        for block in [200; FRAME_SAMPLES * 10].chunks(173) {
            gate.quiet(block);
        }
        assert!(gate.quiet(&[200; FRAME_SAMPLES]));
        assert!(!gate.quiet(&[1200; FRAME_SAMPLES]));
    }

    #[test]
    fn respects_the_user_calibrated_threshold() {
        let mut gate = SpeechActivity::new(0.025);
        assert!(gate.quiet(&[700; FRAME_SAMPLES]));
        assert!(!gate.quiet(&[1200; FRAME_SAMPLES]));
    }
}
